#ifndef MGSCODEC_H
#define MGSCODEC_H

/**
 * @file mgscodec.h
 * @brief Lossless recoding of Gracia format-6 .mint captures (.mgs), and the numerical
 *        attribute coder shared with VGS.
 *
 * A .mgs rebuilds the original .mint byte for byte, so the Gracia runtime reads the
 * result unchanged. Only the chunk payloads are recoded; the metadata region and any
 * trailing bytes are stored verbatim.
 *
 * Every chunk is coded independently, because the runtime reads one whole chunk per
 * request. Inside a chunk, each known array is split into its integer fields and
 * entropy coded with static rANS; the encoder tries several models per array and keeps
 * the smallest result. Bytes that no model covers go to a residue stream, so an
 * unexpected layout costs size, never correctness.
 *
 * A chunk payload starts with a table of its contents and of where each piece lands in
 * the rebuilt chunk. A reader can therefore dispatch items to parallel workers and place
 * their bytes without any knowledge of .mint; only ItemDecoder::decodeItem() needs the
 * metadata, to plan the layout of each item.
 *
 * Plain C++17 without Qt, so the same file builds into the converter and into the
 * WebAssembly decoder used by the viewer. Errors are reported by throwing mgs::Error.
 */

#include <cstddef>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace mgs {

/** Exception thrown by every function in this namespace on malformed input or failure. */
struct Error : std::runtime_error
{
    using std::runtime_error::runtime_error;
};

/** Owning byte buffer. */
using Bytes = std::vector<uint8_t>;

// Container

/** Location of one chunk in the .mint and of its recoded payload in the .mgs. */
struct ChunkEntry
{
    uint64_t mintStart = 0;  ///< Offset of the chunk's bytes in the .mint.
    uint64_t mintSize = 0;   ///< Size of the chunk in the .mint, in bytes.
    uint64_t mgsStart = 0;   ///< Offset of the chunk's payload in the .mgs.
    uint64_t mgsSize = 0;    ///< Size of the payload in the .mgs, in bytes.
};

/** Fixed part of a .mgs file. */
struct Header
{
    uint64_t mintSize = 0;                         ///< Size of the original .mint, in bytes.
    /** Offset in the .mgs and size of the stored metadata region: .mint bytes [0, metadataSize). */
    uint64_t metadataStart = 0, metadataSize = 0;
    /** Offset in the .mgs and size of the stored .mint bytes that follow the last chunk. */
    uint64_t tailStart = 0, tailSize = 0;
    std::vector<ChunkEntry> chunks;                ///< One entry per chunk, in file order.
    uint64_t headerSize = 0;                       ///< Bytes before the first payload.
};

/**
 * Parses the fixed part of a .mgs.
 *
 * @param[in]  data    Start of the file.
 * @param[in]  size    Number of bytes available at @p data; may be a prefix of the file.
 * @param[out] out     Receives the parsed header on success.
 * @param[out] needed  Optional. When more bytes are required, receives a larger size to
 *                     retry with (an estimate, not an exact requirement).
 * @retval true   The header was parsed into @p out.
 * @retval false  @p size bytes are not enough to hold the header.
 * @throws Error  The data is not a .mgs of a supported version, or is malformed.
 */
bool readHeader(const uint8_t* data, size_t size, Header* out, size_t* needed);

/**
 * Converts a whole .mint into a .mgs.
 *
 * @param mint      The .mint bytes.
 * @param size      Size of @p mint in bytes.
 * @param progress  Optional. Called as `progress(done, total)` after each chunk; returning
 *                  false cancels the conversion, which then throws `mgs::Error("cancelled")`.
 * @return The .mgs bytes.
 * @throws Error  On unsupported or malformed input, and on cancellation.
 */
Bytes encodeFile(const uint8_t* mint, size_t size,
                 const std::function<bool(int done, int total)>& progress = {});
/**
 * Rebuilds the original .mint, byte for byte, from a whole .mgs.
 *
 * @param mgs   The .mgs bytes.
 * @param size  Size of @p mgs in bytes.
 * @return The .mint bytes.
 * @throws Error  On malformed or truncated input.
 */
Bytes decodeFile(const uint8_t* mgs, size_t size);

// One chunk, decoded in pieces

/** A byte range within a rebuilt chunk. */
struct Span
{
    uint64_t offset = 0;  ///< Offset within the rebuilt chunk.
    uint64_t size = 0;    ///< Length in bytes.
};

/** The table at the start of a chunk payload. All pointers refer into that payload. */
struct ChunkTable
{
    std::vector<Span> rawSpans;           ///< Spans copied verbatim from rawBytes, in order.
    const uint8_t* rawBytes = nullptr;    ///< Concatenated bytes of the raw spans.

    /** One entropy-coded item of the chunk. */
    struct Item
    {
        Span out;                         ///< Destination of the decoded bytes.
        const uint8_t* payload = nullptr; ///< Coded bytes of the item.
        uint64_t payloadSize = 0;         ///< Size of @ref payload in bytes.
    };
    std::vector<Item> items;              ///< Coded items, in table order.

    std::vector<Span> residueSpans;       ///< Spans filled, in order, from the residue stream.
    const uint8_t* residue = nullptr;     ///< Coded residue stream.
    uint64_t residueSize = 0;             ///< Size of @ref residue in bytes.

    /** Leading bytes a planner needs: the raw part of the table (rank boundaries). */
    const uint8_t* head = nullptr;
    uint64_t headSize = 0;                ///< Size of @ref head in bytes.
};

/**
 * Parses the table at the start of a chunk payload.
 *
 * @param payload  The chunk payload.
 * @param size     Size of @p payload in bytes.
 * @return The table. Its pointers refer into @p payload, which must outlive it.
 * @throws Error  On a malformed table.
 */
ChunkTable readChunkTable(const uint8_t* payload, size_t size);

/**
 * Decodes the items of one chunk.
 *
 * Construct one instance per worker from the .mint metadata (the region described by
 * Header::metadataStart and Header::metadataSize); plan() is cheap to repeat for the same
 * chunk. Not copyable.
 */
class ItemDecoder
{
public:
    /**
     * @param metadata  The .mint metadata bytes.
     * @param size      Size of @p metadata in bytes.
     * @throws Error  On malformed metadata.
     */
    ItemDecoder(const uint8_t* metadata, size_t size);
    /** Releases the decoder. */
    ~ItemDecoder();
    /** Deleted: not copyable. @param other Decoder to copy from. */
    ItemDecoder(const ItemDecoder& other) = delete;
    /** Deleted: not copyable. @param other Decoder to copy from. */
    ItemDecoder& operator=(const ItemDecoder& other) = delete;

    /** @return Number of chunks the metadata describes. */
    size_t chunkCount() const;

    /**
     * Plans the decoding of one chunk from its table head.
     *
     * @param index     Chunk index, less than chunkCount().
     * @param head      ChunkTable::head of that chunk's payload.
     * @param headSize  ChunkTable::headSize.
     */
    void plan(size_t index, const uint8_t* head, size_t headSize);
    /** @return Number of items in the planned chunk. */
    size_t itemCount() const;
    /**
     * @param item  Item index, less than itemCount().
     * @return Decoded size of the item, in bytes.
     */
    uint64_t itemSize(size_t item) const;

    /**
     * Decodes one item of the planned chunk.
     *
     * @param item      Item index, less than itemCount().
     * @param payload   ChunkTable::Item::payload of that item.
     * @param size      ChunkTable::Item::payloadSize.
     * @param[out] out  Destination; must hold itemSize(@p item) bytes.
     * @throws Error  On malformed coded data.
     */
    void decodeItem(size_t item, const uint8_t* payload, size_t size, uint8_t* out) const;

private:
    struct State;
    State* m_state;
};

/**
 * One integer column of a chunk, as the encoder sees it before any model or entropy
 * coding. Intended only for measuring other coders on the same data; the format does not
 * use it.
 */
struct ColumnDump
{
    std::string item;              ///< The .mint array the column came from.
    int column = 0;                ///< Column index within that array.
    std::vector<int32_t> values;   ///< Column values.
};
/**
 * Extracts the integer columns of one .mint chunk. See ColumnDump.
 *
 * @param mint   The .mint bytes.
 * @param size   Size of @p mint in bytes.
 * @param chunk  Chunk index.
 * @return The columns of every known array of the chunk.
 * @throws Error  On malformed input.
 */
std::vector<ColumnDump> dumpColumns(const uint8_t* mint, size_t size, size_t chunk);

// Container-independent numerical coding, shared with VGS

/**
 * Describes one logical array for the numerical coder.
 *
 * Descriptors describe logical arrays, never .mint offsets or metadata. They are validated
 * before any allocation or model invocation, since VGS descriptors arrive over the
 * network. The MGS version-4 bitstream is unaffected by this interface.
 */
struct AttributeSpec {
    /**
     * Element kind, family (model set) and kind-dependent width (see FORMAT.md, numerical
     * descriptor).
     */
    uint32_t kind = 1, family = 0, width = 0;
    /** Row count, samples, intervals and dictionary entries; which apply depends on the family. */
    uint64_t rows = 0, samples = 0, intervals = 0, entries = 0;
    /**
     * Field layout: bit widths of the integer fields for packed kinds, one zero per
     * component for scalar kinds.
     */
    std::vector<int> fields = {0};
    std::vector<uint8_t> ranks; ///< One term count per splat; only for term arrays.
};
/** A logical attribute found in a source .mint chunk. */
struct SourceAttribute {
    std::string name;               ///< Name of the .mint array.
    uint64_t offset = 0, size = 0;  ///< Absolute address in the input; encoder only.
    AttributeSpec spec;             ///< Descriptor of the array.
};
/**
 * Lists the logical attributes of one .mint chunk.
 *
 * @param mint   The .mint bytes.
 * @param size   Size of @p mint in bytes.
 * @param chunk  Chunk index.
 * @return One entry per known array of the chunk.
 * @throws Error  On malformed input or an out-of-range chunk index.
 */
std::vector<SourceAttribute> sourceAttributes(const uint8_t* mint, size_t size, size_t chunk);
/**
 * Validates a descriptor and returns the decoded size of the array it describes.
 *
 * @param spec  Descriptor.
 * @return Size in bytes.
 * @throws Error  When the descriptor is invalid or the array exceeds 1 GiB.
 */
uint64_t attributeSize(const AttributeSpec& spec);
/**
 * @param spec  Descriptor.
 * @return Number of models available for the descriptor's family; valid models are
 *         0 to count - 1.
 * @throws Error  When the descriptor is invalid.
 */
int attributeModelCount(const AttributeSpec& spec);
/**
 * Encodes one array with the given model, using the MGS (8-bit renormalising) stream.
 *
 * @param spec   Descriptor.
 * @param model  Model index, less than attributeModelCount(@p spec).
 * @param data   Array bytes.
 * @param size   Size of @p data; must equal attributeSize(@p spec).
 * @return The coded bytes.
 * @throws Error  On an invalid descriptor, model or size.
 */
Bytes encodeAttribute(const AttributeSpec& spec, int model, const uint8_t* data, size_t size);
/**
 * Entropy table search effort.
 *
 * Thorough searches the legal table precisions and more high/low bit splits. It keeps
 * Standard as a candidate and changes neither the models nor the decoded values.
 */
enum class EntropySearch { Standard, Thorough };
/**
 * Entropy backend of a VGS attribute.
 *
 * VGS 5 selects the backend independently for each attribute. Rans16 is retained as a
 * size-budget candidate; MGS always keeps its own stream.
 *
 * - Rans16: rANS renormalising in 16-bit words.
 * - Fse: FSE.
 * - Pcodec: Pcodec.
 * - Fse8: FSE variant (codec ID 5).
 */
enum class VgsEntropy : uint32_t { Rans16 = 1, Fse = 2, Pcodec = 3, Fse8 = 5 };
/**
 * Encodes one array for VGS with the given entropy backend.
 *
 * @param spec    Descriptor.
 * @param model   Model index, less than attributeModelCount(@p spec).
 * @param data    Array bytes.
 * @param size    Size of @p data; must equal attributeSize(@p spec).
 * @param codec   Entropy backend.
 * @param search  Entropy table search effort.
 * @return The coded bytes.
 * @throws Error  On an invalid descriptor, model, size or backend.
 */
Bytes encodeVgsAttribute(const AttributeSpec& spec, int model, const uint8_t* data, size_t size,
                         VgsEntropy codec, EntropySearch search = EntropySearch::Standard);
/**
 * Encodes one array with the MGS stream and the given search effort.
 *
 * @param spec    Descriptor.
 * @param model   Model index, less than attributeModelCount(@p spec).
 * @param data    Array bytes.
 * @param size    Size of @p data; must equal attributeSize(@p spec).
 * @param search  Entropy table search effort.
 * @return The coded bytes.
 * @throws Error  On an invalid descriptor, model or size.
 */
Bytes encodeAttribute(const AttributeSpec& spec, int model, const uint8_t* data, size_t size,
                      EntropySearch search);
/**
 * Encodes one array with the VGS v4 entropy stream (VgsEntropy::Rans16).
 *
 * The numerical columns and models keep their logical meaning, but rANS renormalises in
 * 16-bit words; MGS keeps its older 8-bit stream and can still read its own files.
 *
 * @param spec    Descriptor.
 * @param model   Model index, less than attributeModelCount(@p spec).
 * @param data    Array bytes.
 * @param size    Size of @p data; must equal attributeSize(@p spec).
 * @param search  Entropy table search effort.
 * @return The coded bytes.
 * @throws Error  On an invalid descriptor, model or size.
 */
Bytes encodeVgsAttribute(const AttributeSpec& spec, int model, const uint8_t* data, size_t size,
                         EntropySearch search = EntropySearch::Standard);
/** Optional decoding profile, accumulated across calls. */
struct DecodeStats {
    /** Time spent reading entropy tables and decoding symbols, in milliseconds. */
    double tableMilliseconds = 0, symbolMilliseconds = 0;
    /** Streams and symbols decoded, total table payload bytes, and the largest table in bytes. */
    uint64_t streams = 0, symbols = 0, tablePayloadBytes = 0, maxTableBytes = 0;
};
/**
 * Decodes one VGS array coded with the given entropy backend.
 *
 * @param spec   Descriptor.
 * @param model  Model index the array was coded with.
 * @param data   Coded bytes.
 * @param size   Size of @p data in bytes.
 * @param codec  Entropy backend the array was coded with.
 * @param stats  Optional; accumulates timings and counts when non-null.
 * @return The decoded array, attributeSize(@p spec) bytes.
 * @throws Error  On an invalid descriptor, model or backend, or malformed coded data.
 */
Bytes decodeVgsAttribute(const AttributeSpec& spec, int model, const uint8_t* data, size_t size,
                         VgsEntropy codec, DecodeStats* stats = nullptr);
/**
 * Decodes one array coded with the MGS stream.
 *
 * @param spec   Descriptor.
 * @param model  Model index the array was coded with.
 * @param data   Coded bytes.
 * @param size   Size of @p data in bytes.
 * @return The decoded array, attributeSize(@p spec) bytes.
 * @throws Error  On an invalid descriptor or model, malformed data, or trailing bytes.
 */
Bytes decodeAttribute(const AttributeSpec& spec, int model, const uint8_t* data, size_t size);
/**
 * As decodeAttribute(const AttributeSpec&, int, const uint8_t*, size_t), with optional
 * profiling. Timing is disabled on the normal path.
 *
 * @param spec   Descriptor.
 * @param model  Model index the array was coded with.
 * @param data   Coded bytes.
 * @param size   Size of @p data in bytes.
 * @param stats  Optional; accumulates timings and counts when non-null.
 * @return The decoded array.
 * @throws Error  On an invalid descriptor or model, malformed data, or trailing bytes.
 */
Bytes decodeAttribute(const AttributeSpec& spec, int model, const uint8_t* data, size_t size,
                      DecodeStats* stats);
/**
 * Decodes one array coded with the VGS v4 stream (VgsEntropy::Rans16).
 *
 * @param spec   Descriptor.
 * @param model  Model index the array was coded with.
 * @param data   Coded bytes.
 * @param size   Size of @p data in bytes.
 * @param stats  Optional; accumulates timings and counts when non-null.
 * @return The decoded array.
 * @throws Error  On an invalid descriptor or model, or malformed data.
 */
Bytes decodeVgsAttribute(const AttributeSpec& spec, int model, const uint8_t* data, size_t size,
                         DecodeStats* stats = nullptr);

/**
 * Decodes a chunk's residue stream.
 *
 * @param payload   ChunkTable::residue.
 * @param size      ChunkTable::residueSize.
 * @param[out] out  Destination; must hold @p count bytes.
 * @param count     Total size of the residue spans, in bytes.
 * @throws Error  On malformed data.
 */
void decodeResidue(const uint8_t* payload, size_t size, uint8_t* out, size_t count);

/**
 * Decodes a whole chunk on the calling thread.
 *
 * @param metadata      The .mint metadata bytes.
 * @param metadataSize  Size of @p metadata in bytes.
 * @param index         Chunk index.
 * @param payload       The chunk's .mgs payload.
 * @param size          Size of @p payload in bytes.
 * @return The rebuilt .mint chunk.
 * @throws Error  On malformed data.
 */
Bytes decodeChunk(const uint8_t* metadata, size_t metadataSize, size_t index,
                  const uint8_t* payload, size_t size);

} // namespace mgs

#endif // MGSCODEC_H
