# VFGS version 5: the `.vgs` and `.pgs` container

A capture is a 4D Gaussian splat recording: a timeline of frames, each a few hundred
thousand splats, laid out so a player fetches and decodes one chunk of time at a time
rather than the whole file.

This document describes the bytes: what is in a capture and where. What to call to read
one is in the decoder's own README, and how the projects here are built is in the
repository's.

A `.vgs` is **compressed or uncompressed**. Compressed, its attribute pages are coded with
VGS's per-attribute FSE, Pcodec, rANS16 or Raw selection; uncompressed, every page is stored
as it is (Raw), for cases where CPU time matters more than bytes. Nothing else differs, and
the extension is the same: the header declares the codec per attribute, so a reader learns
which it has from there (`isUncompressed()` in the decoder) and reads both with the same
code. Writers choose when saving.

Independently, a `.vgs` is **lossless or lossy**. Lossless keeps every value of its source
(encoding 0); lossy (encoding 3) fits the capture with rigid bones and slow per-splat curves
at under half the size and plays a little faster, at a small visible loss. The header's
`encoding` says which, so a reader learns it from there like the codec; writers choose when
saving, and both may be compressed or not.

The same container with one frame is a **`.pgs`, PGS (Plain Gaussian Splatting): a static
capture** (a scanned character or prop rather than a performance), written by the PGS Editor
(`pgseditor/`). See *Static captures* below. VGS stands for Video Gaussian Splatting.

The container holds named, independently paged attributes, not the source's bytes.
The format-6 `.mint` importer preserves every value needed to render its source,
including f16 bit patterns used by the frame evaluator, while canonicalizing the
unused ninth SH2 coefficient slot to zero. It drops the source container's metadata,
padding and opaque residue. VGS has its own signed header, chunk directory, playback
metadata, layers and entropy bitstream; it is **not** a `.mint` and must not be handed
to the Gracia runtime. MGS reconstructs `.mint` byte for byte and retains its older
8-bit entropy stream. The two formats are not wire-compatible.

## What a reader gets

- Everything the capture says about itself - title, author, project, take, studio,
  copyright, tags, an identifier and when it was written - before any frame is fetched.
- An Ed25519 signature over that whole region, so whether a file is genuine is decided
  from about a kilobyte, with none of the payload downloaded.
- Global spherical harmonic degree, timing at the source's own frame rate, source bounds,
  the largest number of active splats in any frame and the largest chunk record count.
- How the capture is meant to play - once, in a loop or there and back - so every player
  starts it the same way; and, reserved for later, how the performer moved while
  captured (in place or walking) and how fast.
- A chunk table: where each span of time is in the file and what it covers, so a player
  can seek without reading anything else.
- Optionally, how the whole capture moves: a rigid motion with uniform scale per sample,
  stored beside the native data rather than baked into it (see Motion samples).
- Base colour, static spherical harmonics and temporal spherical harmonics as three
  independently downloadable contiguous layers, so a reader that evaluates colour detail
  on the GPU, or not at all, can skip fetching it.
- A digest on every chunk directory and every stored page, all of them reachable from the
  signature, so corruption and tampering are caught where they happen rather than
  producing wrong frames.

## Spherical harmonic degree

The header's `shDegree` says how much of the higher-order SH the file kept, and the encoder
takes it as an option rather than always writing what the source had. The index arrays are
planes of three coefficients, one 32-bit word per splat each, so a degree keeps whole
planes: five at degree 3, three at degree 2, one at degree 1, none at degree 0, where both
SH layers are absent. Degree 2 has its DC coefficient plus eight higher-order
coefficients. Its three higher-order storage planes have room for nine, so the ninth
position is only padding and is never evaluated. VGS v5 writes that position's index
and codebook entries as zero,
including across page boundaries. Readers evaluate whole bands only, so canonicalizing
that slot does not change any evaluated coefficient.

The plane count also appears in each SH index page's `width`, which is what sizes the page.
The signed header is authoritative: a v5 reader rejects an inconsistent plane count. On
`boxing.mint` the degrees measure 44.85, 38.40, 31.99 and 28.78 MB — degree 2 costs 14.4%
less than degree 3, and it is a third of the shader's work in the viewer as well.

The encoder can also lower the degree per splat, which the format does not need to know
about (`--sh-prune <rms>`, `EncodeOptions::shPruneTolerance`, off by default). Each splat
keeps the lowest degree whose dropped bands differ from what it had by at most that RMS,
over the dropped coefficients and colour channels at its worst sample, and its dropped
coefficients point at the static and temporal codebook entries nearest zero. Many splats
then share one index, which the entropy coder stores in a few bits. It is lossy, saves
bytes rather than decoding work, and every reader decodes the result unchanged. On
`boxingfull.mint` at degree 2 (187.4 MB): 0.04 saves 2.1% (SH RMS error 0.014), 0.06
7.2% (0.030), 0.08 11.6% (0.042); degree 1 saves 14.6% at 0.044, but every splat loses
its second band, up to 0.51 for one coefficient against 0.19 at 0.08.

## Import profile and current limits

The current importer accepts the observed SH degree 3 format-6 profile, at whatever frame rate the
source was captured: the timebase is taken from the source, each chunk's duration over
its interval count, and written as the exact fraction that gives it back (1/30, 1/25,
1001/30000). Every chunk must agree on it. Chunks have 1..255 intervals, one dictionary
group followed by splat groups. Unknown nonzero header fields,
nonempty auxiliary top-level records, unknown blocks, missing supported attributes and
unsupported sampling/SH layouts fail explicitly. The rank grouping is retained; inside
each run of equal position and rotation rank the encoder stores splats along a Morton
curve through their quantised positions (base position, or first sample), permuting
every per-splat array together, so the plain model's row-to-row steps are small (about
2% smaller files). Readers must not rely on splat order: it is any order the rank
boundaries allow, and the same splat may sit at a different index in another chunk.
`--no-spatial-order` keeps the source order. Bounds are measured, not copied: the encoder decodes each chunk it has just written and takes the extent of its live splats over the chunk's own sample grid, which is exact because positions move linearly between samples; a moving capture's box is widened for its motion as Motion samples describes.
Positions are in source local space; rotations use the conventions below. A capture with
motion samples moves as a whole on top of that, and its bounds are where it is after the
motion; see Motion samples.

Spatial page bounds/culling, local dictionary dependencies, temporal
rotation checkpoints and GPU motion evaluation remain roadmap work.
Pages are numerical work units, not spatial tiles. Each splat group depends on the
chunk's shared dictionaries; no chunk depends on another chunk. The temporal SH entry
array normally stays in one page to retain its sample-major predictor; the encoder
can opt into splitting it on complete sample boundaries.

### The encoding field

`encoding` at offset 132 says how the attribute data is built. It is deliberately separate
from the per-attribute codec in the policy table, which only says how a page's bytes are
packed after the fact. A different encoding means the arrays themselves are formed
differently, so a reader that does not know a value must refuse the file rather than
decode it into something plausible and wrong.

| encoding | What the chunks hold |
|---:|---|
| 0 | Per-chunk trajectories imported from `.mint`: the scheme most of this document describes. |
| 1 | Reserved for the opt-in temporal experiment (`experiments/temporal`); no production reader accepts it. |
| 2 | Splats with a life and a rigid motion over it (TRiGS), static attributes as SOG v2 stores them: see *Encoding 2* below. **Draft**: no reader implements it yet. |
| 3 | Lossy: every record a track riding one of a few thousand rigid bones, its attributes slow splines: see *Encoding 3* below. **Draft**. |

Readers in the field accept 0 only.

## Compression and raw mode

`Compression::Auto` measures Raw, FSE, FSE8, Pcodec-symbol and Pcodec-numeric
candidates, plus the rANS16 reference, over **all pages** of each attribute.
It chooses a minimum-payload numerical model/type per codec and a fast global
mixture with less than 1% growth against rANS. Costs include 16-byte page
alignment. Header and directory layouts do not grow. A bounded Pareto search
uses deterministic decode-work priors from the portable WASM experiment, not
native timing on the encoder's machine. It is a performance heuristic, not a
promise for every capture or phone. One policy applies to an attribute across
all groups and chunks. `Compression::None` skips all trials and assigns Raw.

FSE and Pcodec introduce no additional quantization; every coded page must
reconstruct the original logical array bytes. The implementation vendors FSE
and pco 1.0.4; Cargo is a build dependency only, not a browser dependency.

Raw data retains its binary numerical packing (including quantized values, VQ indices
and f16 fields already present in the source). It is not expanded float32 frame data.
The JavaScript reader goes through the same WebAssembly decoder whatever the codec, so
every check here applies to it unchanged. Checksums and directory parsing still consume CPU time; direct GPU
upload requires shaders that understand these attribute representations and any upload
alignment required by the graphics API.

Extra payloads, chunk payloads and page payloads each start on a **16-byte boundary**, with
zero padding in between, so a reader can hand a page to a GPU upload without first copying it
into an aligned buffer. A chunk's stored size ends at its last page and carries no trailing
padding. Alignment costs about 1.4 KB in a 45 MB capture.

Pages target 65,536 rows by default (configurable from 1,024 to 1,048,576). Temporal
pages start/end on complete trajectory boundaries. Term pages end on complete splats.
SH index pages gather the corresponding row range from the planes selected by degree. There is
no entropy state shared between pages. File payloads are not implicitly padded/aligned.

## Wire conventions

All integers and IEEE doubles are little-endian. Offsets and sizes are bytes. No native
struct layout is written. Decoders reject unknown versions, required flags, codecs and
unsafe sizes. Current implementation caps one decoded page at 1 GiB; the browser also
caps headers/directories at 64 MiB. Production applications should use lower memory
budgets appropriate to the device. CRC32 is IEEE CRC-32, not cryptographic authentication.

### Authenticity

A capture is signed. Everything a reader needs in order to know what the file is and
where its data lives - the fixed header, the policy, layer, extra and chunk tables, and
the metadata block - is one contiguous region from byte zero, and an Ed25519 signature
over exactly that region follows it. The payload is not signed: captures run to hundreds
of megabytes and are streamed, so a reader that had to hash the whole file before
playing anything would not be a streaming reader.

    [fixed header][policies][layers][extras][chunk table][metadata]   <- signed region
    [signature block]                                                  <- 80 bytes
    [extras payloads][chunk 0][chunk 1]...

The signed range is `[0, signedSize)` and the signature block starts at `signedSize`.
There is no canonicalisation step and nothing to agree about between implementations:
both sides sign and verify a byte range.

The signature reaches past its own region through digests that sit inside it. Each chunk
table entry carries a digest of that chunk's directory, and each extra table entry a
digest of that extra's bytes, so a directory or a thumbnail is authenticated when it is
read rather than when the file is opened. A digest is SHA-512 truncated to its first 16
bytes; SHA-512 rather than a second hash because Ed25519 needs it anyway.

**A reader opens a capture with two reads.** The first `FixedHeaderSize` bytes give
`signedSize`; `[0, signedSize + 80)` is then read and verified. Nothing else is fetched
to decide whether a file is genuine: on a 194 MB capture that is about 1.2 kB.

**Every failure answers the same way.** A missing, truncated, malformed or wrong
signature, an unknown algorithm, an unknown key id, or a file that cannot be read as far
as its signature, all report exactly `invalid 4dgs capture` - no detail about which check
failed, which would only help whoever is trying to get past them. A reader that cannot
authenticate a capture does not decode it.

**Keys rotate without a format change.** The signature block names the algorithm and the
key id, and a reader keeps a table of trusted keys, so a new pair is a new id and an
extra entry: files already in the field keep verifying until nothing signed with the old
key is left. The authoring key lives only in the program that writes captures; a reader,
native or web, holds the public half.

### Signature block: 80 bytes, at signedSize

| Offset | Type | Meaning |
|---:|---|---|
| 0 | u32 | algorithm = 1: Ed25519 |
| 4 | u32 | keyId: which key pair signed this |
| 8 | u32 | signatureSize = 64 |
| 12 | u32 | reserved = 0 |
| 16 | u8 ? 64 | detached Ed25519 signature over `[0, signedSize)` |

### Metadata block

Fixed field order, no names on the wire, UTF-8 throughout, and inside the signed region,
so what a capture says about itself arrives with the first read and cannot be edited
afterwards. Strings are `u32` length then bytes, bounded at 1024 bytes each and 64 kB for
the whole block; a reader rejects a malformed UTF-8 sequence rather than replacing it.

| Order | Type | Field |
|---:|---|---|
| 1 | u8 ? 16 | uuid, raw bytes rather than text |
| 2 | string | id, the catalogue identifier, written by hand |
| 3 | string | title |
| 4 | string | author |
| 5 | string | projectName |
| 6 | string | takeName |
| 7 | string | captureStudio |
| 8 | string | copyright |
| 9 | string | softwareName |
| 10 | string | softwareVersion |
| 11 | u32 + strings | tags, at most 64 |

**Two identifiers, two questions.** `uuid` answers *which file is this*: it is derived
when the capture is written, from the metadata, the chunk digests and the instant of
writing, so two exports of the same take are two identifiable files. `id` answers *which
asset is this*: free text belonging to a catalogue outside this format, written by a
person, and left alone by every tool here. The authoring pipeline defaults it to the
source file's name, which is at least something searchable.

The derived identifier is marked version 8 (RFC 9562), the label for a custom
derivation: it is neither random nor the SHA-1 name-based scheme of version 5.

The two JSON metadata extras stay as they were, for whatever a project wants to carry
that these fields do not describe.

### Fixed header: 256 bytes

| Offset | Type | Field |
|---:|---|---|
| 0 | u32 | magic `VFGS` = `0x53474656` |
| 4 | u32 | version = 5 |
| 8 | u64 | headerSize: the fixed header and the four tables |
| 16 | u64 | signedSize: headerSize plus the metadata block; where the signature starts |
| 24 | u64 | fileSize |
| 32 | u32, u32 | timeNumerator, timeDenominator: one tick lasts num/den seconds |
| 40 | u64 | frameCount (playback intervals; closing samples are not extra frames) |
| 48 | u64 | durationTicks |
| 56 | u64 | maxSplatsPerFrame |
| 64 | u64 | maxChunkSplatRecords |
| 72 | f64 ? 6 | measured bounds over every frame, minXYZ then maxXYZ |
| 120 | u32 | shDegree, 0 to 3 |
| 124 | u32 | shBasis = 1: real SH, INRIA/3DGS ordering and constants |
| 128 | u32 | coordinates: 1 original .mint local coordinates; 2 TRiGS/COLMAP, y down (encoding 2 only) |
| 132 | u32 | encoding: 0, 2 or 3 (see *The encoding field*) |
| 136 | u32 | policyCount |
| 140 | u32 | chunkCount |
| 144 | u32 | target pageRows |
| 148 | u32 | extraCount |
| 152 | u32 | layerCount |
| 156 | u64 | startTick: where this capture begins on its own timeline |
| 164 | u32 | metadataSize |
| 168 | u64 | createdMillis: when the file was written, milliseconds since the Unix epoch, UTC |
| 176 | u32 | playbackMode: 0 once, 1 loop, 2 ping-pong (see below) |
| 180 | u32 | motionType: 0 in place, 1 walking (reserved, see below) |
| 184 | f32 | movingSpeed: units per second (reserved, see below) |
| 188 | u32 | renderHints: how the splats are meant to be drawn, as bits (see below) |
| 192 | u8 × 64 | reserved = 0, for fields still to come; with encoding 2 the first eight are `maxResidentRecords` (u64, see *Encoding 2*) |

`headerSize = 256 + 24 * policyCount + 16 * layerCount + 40 * extraCount + E * chunkCount`,
with chunk entries of `E = 80` bytes, or 88 with encoding 2,
and `signedSize = headerSize + metadataSize`. The header block holds the policies, then
the layer table, then the extras table, then the chunk index, then the metadata.

The version is exact. Version 5 retains the 256-byte header layout and numerical
attribute semantics of version 4, and adds FSE/Pcodec policy codecs. Earlier VGS
versions are rejected, uncompressed files included. Re-exporting is required;
rewriting the version field alone does not migrate payloads or signatures.
The 64 reserved bytes remain zero.

**When it was written.** `createdMillis` is inside the signed region, so it is the
capture's own statement rather than a filesystem timestamp that copying, uploading or
re-downloading would destroy. UTC, so it means the same thing wherever it is read, and an
input to the derived identifier, which is what separates two exports of one take.

**How it plays.** `playbackMode` is how the capture's author means it to run: `0` plays
it once and holds the last frame, `1` loops it, `2` plays it there and back. Encoders
write `1` unless told otherwise. It is a default, not a rule: every player starts a
capture this way, and may still let its user choose another. Inside the signed region,
so it stays what the author set. A reader refuses any other value, and a non-zero
reserved field.

**How the performer moved.** `motionType` and `movingSpeed` are reserved: written and
checked, not yet read by any player. `motionType` says whether the performer stayed on
the spot (`0`, the default) or walked (`1`); a walking capture is still stored where it
was captured, and `movingSpeed`, in the capture's units per second, says how fast a
player should carry it along: along +Z of the capture's own space, from the start of the
timeline. To walk another way, the capture is rotated before it is written. Encoders
write `0` and `0.0` unless told otherwise. More
motion types may follow; a reader refuses one it does not know, and a speed that is not
a finite number.

**How it is drawn.** `renderHints` is a set of bits about how the splats are meant to be
drawn. Bit 0, *anti-aliased splats*: the capture was trained with anti-aliasing
(Mip-Splatting's screen-space filter). A renderer that widens a splat smaller than a
pixel to a pixel lowers its opacity by the same factor, the square root of the
footprint's determinant before over after the widening - PlayCanvas' gsplat `antiAlias`,
for one. Such training leaves needle splats far thinner than a pixel; drawn at full
opacity they show as solid coloured lines. Captures converted from Gracia `.mint` carry
it. Hints change how a capture looks, never what it holds, so unlike every other field a
reader ignores bits it does not know instead of refusing the capture, and later hints
cost older readers nothing. They are inside the signed region like the rest of the
header: switching one afterwards is an edit, and the capture stops verifying.

**Timebase.** A tick lasts `timeNumerator / timeDenominator` seconds, so 24, 25, 30, 50,
60 and 30000/1001 are all expressible; readers accept 1 to 1000 ticks per second. Frames
are ticks. `startTick` lets a capture carry its position on an external timeline, for
syncing with audio or other takes; it is 0 unless an encoder sets it.

**Chunk length.** Each chunk declares its own interval count, 1 to 255, so an encoder
chooses the length and may vary it (a shorter chunk at a cut, for instance). A chunk is the
unit of random access: reaching any frame costs decoding its chunk and nothing before it.

Shorter is not better here. Most of a chunk is paid once per splat, not per sample:
measured on `boxing`, 32.11 MB of its 44.82 MB are SH indices, residual terms, bases,
scales and lifetimes, and only 12.72 MB are the dictionaries that scale with the 32
intervals. Re-cutting that capture into shorter chunks would cost +72% at 16 intervals,
+215% at 8 and +501% at 4. Around one second per chunk is the sensible default: 30
intervals at 30 Hz, which is also what the MINT profile produces (32).

**Spherical harmonics.** `shDegree` 0 to 3 describes the whole capture. Degree 0 means
base colour only, and such a file declares no SH layers. The MINT import profile writes
degree 3.
For degree d, RGB has `(d+1)^2` coefficients per channel including DC; DC is stored
separately. Header degree describes the complete capture, not the currently loaded layer.
`maxSplatsPerFrame` counts splats whose lifetime satisfies `frame >= start && frame+1 <= end`.
`maxChunkSplatRecords` counts all splat records in the largest chunk, including those not
simultaneously alive. Consumers must not use the frame maximum to size chunk storage.

Each **policy** is six u32: attribute ID, codec (0 Raw, 1 rANS16, 2 FSE, 3 Pcodec symbols, 4 Pcodec numeric, 5 FSE8), model, model family,
flags and a zero. Flag bit 0 marks the attribute **optional**: a reader that cannot name
the attribute may skip its pages and still reconstruct a frame. An attribute ID a reader
does not know is accepted when it is optional, whichever range it is in, and refused when
it is not, rather than silently dropped. IDs at or above 0x8000 are for vendors; below
that, for this specification. This is how the format grows without breaking readers
already in the field: a later revision's optional attribute reaches older readers as one
they skip.

Each **layer** is four u32: id, kind, dependsOn, flags(0). Layer 0 is always the base
layer and depends on nothing; later layers have increasing ids and depend on a layer
already declared. Kinds are 0 base, 1 static higher-order SH, 2 temporal higher-order SH,
and 0x8000 and above for vendors. The table exists so a reader knows what it may skip and
what a layer needs, instead of three meanings fixed in code.
Each **extra** is 40 bytes: u32 type, u32 format, u64 absolute offset, u64 size, then a
16-byte digest of the extra's bytes. The digest sits in the signed table, so an extra read
later is checked against the signature without having been fetched to open the file.
Each **chunk index entry** is: five u64 (startTick, intervals, splats, absolute offset,
stored size), a 16-byte digest of the chunk's directory, then six f32: a box (minXYZ,
maxXYZ) holding every live position in the chunk; with encoding 2 a u64 `liveUntilTick`
follows (see *Encoding 2*). The box lets a reader cull a chunk, pick a
level of detail, or fit a shadow map to the capture without decoding anything, and the header
box is the union of these. Files written before this was measured carry the position
quantization range instead, which is the same on all three axes and several times the size of
the capture: it contains the positions, so it is safe, but a reader that fits anything to it
should intersect it with the header box. Chunk time intervals are contiguous. Policies
come first in the header block, then the layer table, then the extras table, then the
chunk index.

### Extras: metadata, thumbnails and vendor payloads

Extras are optional payloads the header addresses. Their bytes sit **between the header and
the first chunk**, so a player skips them with one range request and a thumbnail reader
fetches only its own bytes. A file with none costs nothing beyond `extraCount = 0`.

| type | Meaning | format |
|---:|---|---|
| 1 | capture metadata | 1: a single UTF-8 JSON object |
| 2 | thumbnail | 1 PNG, 2 JPEG, 3 WebP |
| 3 | audio | 1 MP3, 2 AAC, 3 Opus, 4 WAV |
| 4 | second metadata block | 1: a single UTF-8 JSON object |
| 5 | proxy mesh (reserved: see *Static captures*) | 1: glTF 2.0 binary (`.glb`) |
| 6 | shared dictionary, encoding 2 only and required there (see *Encoding 2*) | 1: a chunk payload |
| >= 0x8000 | vendor payload | defined by that vendor |

Audio is carried as delivered and is not transcoded: a clip then travels as one file that
already knows what it sounds like, and a player fetches the track with a single range
request without touching a byte of splat data. The track's time zero is tick 0 of the
external timeline: a player plays it from `startTick` seconds-worth in, plus the playback
time. That is how an edited range of a longer take keeps its whole, untouched track and
stays in sync - the editor writes the range's first source frame into `startTick`. The two metadata blocks are separate on
purpose — block 1 belongs to whoever produced the capture, block 2 to whoever uses it, and
neither has to parse or preserve the other's.

Type 5 is reserved as described under *Static captures*: readers accept it in format 1 and
skip it, so files that carry one later play in readers already in the field. Type 6 is
the one extra a frame cannot be reconstructed without, and exists only in encoding 2,
which readers in the field refuse anyway. Types 7..0x7FFF are reserved for future
revisions of this specification; a version 5 reader rejects them rather than guessing. Vendor payloads must be ignorable: a reader that does not
know a vendor type skips it and still plays the capture. Metadata keys `creator`, `source`,
`take`, `capturedAt`, `license` and `units` are reserved by this specification; anything
else belongs under a vendor-prefixed key. Each extra's bytes are checked against the
digest in its table entry when they are read: none is needed to reconstruct a frame, so
none is fetched to open the capture, but none comes back unverified either.

### Static captures: `.pgs`

Written by the PGS Editor (`pgseditor/`), from a 3D Gaussian Splatting PLY.

A `.pgs` is this same container holding **one frame**: `frameCount` 1, one chunk of one
interval, every splat alive for it. Nothing else differs, and a reader of `.vgs` reads it as
it is; the extension tells tools that it is a still (an asset to place, as a PLY is)
rather than a clip, and so does the header (`frameCount` 1). Its pages may be compressed or
uncompressed, declared per attribute as in any `.vgs`. Being one frame, it carries no
temporal harmonics layer and no motion samples, and `playbackMode` is ignored.

It may carry a **proxy mesh** (extra type 5, format 1: one glTF 2.0 binary, `.glb`): a
closed, simplified surface of the subject, in the capture's own space and units, for what
splats do poorly in an engine: casting shadows into shadow maps, collision, occlusion and
picking. Nothing needed to show the splats is in it, so a reader that has no use for it
skips it. It may carry its material too, a matte dielectric with a base colour texture and
a tangent-space normal map embedded in the `.glb` (the PGS Editor bakes them from the
splats, or from the photos they were trained from): a reader may then draw it where splats
are not wanted, as a distant level of detail or a preview, but the splats remain the
capture. Only one per file; the extra's digest is in
the signed table like any other. A capture of more than one frame does not carry one: how a
mesh would follow a moving performer is left to a later revision.

### Chunk directory

Four u32: magic `VCHK` (`0x4b484356`), groupCount, pageCount, directorySize.
Next come group records, then variable-length page records. Directory checksum covers
all directory bytes. Page payloads immediately follow, sorted by layer (0, 1, 2).

Each **group** occupies 128 bytes:

- u32 type (0 dictionary / 1 splats), u32 flags (bit 0 direct positions, bit 1 direct rotations).
- u64 splats, intervals, meshSamples (depth-proxy quota).
- u64 ? 6 dictionary counts: static SH entries, temporal SH entries, SH0 trajectories,
  opacity trajectories, rotation trajectories, position trajectories.
- f64 positionMin, positionMax, trajectoryMin, trajectoryMax.
- u64 ? 2 reserved zeros.

Dictionary fields unused by a splat group and splat fields unused by a dictionary group
are zero. Dictionary group is group 0; splat groups follow in source order.

Each **page** starts with:

- u32 attribute ID, group index, layer ID, stored-payload CRC32.
- u64 firstRow, totalRows, payload offset relative to chunk start, stored size, decoded size.
- Numerical descriptor below.

Pages cover each logical array exactly, without gaps or overlaps. `firstRow` indexes
logical rows, which are terms for term arrays, samples for temporal arrays, and splats
for ordinary splat arrays. SH planes are reassembled using firstRow in **each** plane,
not by concatenating page byte buffers. Layers are 0 base (including DC), 1 all static
higher-order SH, 2 all temporal higher-order SH. Layers 1/2 require base for rendering.

### Numerical descriptor and entropy payload

- u32 kind, family, packed width, fieldCount.
- u64 rows, samples, intervals, entries.
- u32 ? fieldCount bit widths (zero placeholders for scalar columns).
- u32 rankRunCount; per run: u32 rank, u32 count. Ranks strictly increase; reconstruct
  one rank per splat for term models. Non-term arrays have no rank runs.

Kinds: 0 f16 interleaved columns; 1 u8 interleaved columns; 2 packed words; 3 SH
planes; 4 u16 rotation terms; 5 u32 position terms (u16 dictionary index + f16 weight).
Families 0..9: plain, time, entry, channels, runs, lifetimes, quaternion base, quaternion
time, rotation terms, position terms. Models, field extraction and f16 rank mapping
follow [sections 6 and 7 of the numerical coding document](docs/NUMERICAL_CODING.md#6-columns),
but the entropy stream is VGS-specific as described below. A VGS payload
has **no model prefix**: that value is fixed in the global policy. This reuses numerical
coding only; no MGS header, chunk table, original offsets or .mint metadata is embedded.
Raw pages contain exactly the logical array bytes, without the numerical transform.

**Codec 1: VGS rANS16.** Symbols retain the policy's numerical model and context
tables. Frequency precision is stored per stream in 12..16 bits; streams with at least
4,096 symbols use four interleaved states (`i mod 4`), shorter ones use one. The
encoder starts each state at `L = 2^16`, processes symbols backwards and, while
`x >= ((L >> bits) << 16) * frequency`, appends the low and then high bytes of
the low 16 bits to that state's reverse stream before shifting `x` by 16. It then
updates `x = floor(x/frequency)*M + (x mod frequency) + cumulative`, with
`M = 2^bits`. Each reverse stream receives its final 32-bit state and is reversed
for storage. The decoder reads that state in big-endian order, recovers symbols
using the stored slot/frequency/cumulative tables, and replenishes with **two
bytes at a time in big-endian order** while `x < 2^16`. Streams must consume
their encoded bytes exactly. All bounds and malformed-table checks apply before
using untrusted bytes. This is a different wire format from MGS's 8-bit rANS
(`L = 2^23`); neither decoder may silently use the other.

**Codecs 2 and 5: FSE.** Numerical models and contexts retain their meanings.
Codec 2 searches 12/8-bit high-symbol splits; codec 5 fixes the split to 8 bits.
The decoder is identical for both because the split is recorded in each wide
column. Each symbol stream stores varuint alphabet size (1..4096), u8 frequency
precision (8..12), varuint context count, then normalized frequencies per context.
Frequency modes 0/1/2 retain the empty/sparse/dense varint tables. Mode 3 stores a
varuint byte length and the FSE NCount representation. The writer validates the
NCount roundtrip and falls back to a varint table if it cannot represent a sparse
U16 alphabet exactly. Precision is min(12,max(8,bitlen(maxPresent-1)+2)), with the
empty case treated as zero present bits. All nonempty context frequencies sum to
2^precision. A u8 state count is 4 at >=4096 symbols, otherwise 1. A varuint byte
length precedes one backwards FSE bitstream, including flushed final states.
Symbol i uses state i modulo stateCount and its numerical context. All final
states must be zero and the bitstream consumed exactly. Tables use the pinned
FSEU16 implementation, with 12-bit symbols and 4-byte decoding entries.

**Codec 3: Pcodec symbols.** Keep the VGS numerical models and wide-bit packing,
but merge entropy contexts. Each symbol stream is varuint alphabet size,
varuint context count (always 1), varuint symbol count, varuint compressed length,
then a standalone Pco u32 stream. Decoding verifies the expected count and symbol
range before reconstructing the original packed columns.

**Codec 4: Pcodec numeric.** Bypass the VGS numerical models. Policy model is the
numeric reinterpretation: 1=u8, 2=u16, 4=u32, 5=f16. Model 5 is permitted only for
half-valued attributes. Page payload is a standalone Pco stream over the logical
page bytes viewed as that little-endian type; the decoded byte count must equal
`decodedSize`. The writer uses compression level 8 with eight-bit type support.
This preserves half NaN payloads, signed zero and all integer/packed bit patterns.
The encoder chooses the type globally by payload bytes for each attribute.


The temporal SH entry dictionary may occupy one page or several contiguous blocks
of complete samples. Each block begins on an `entries`-row boundary and resets its
entry predictor at that boundary. Its `firstRow` places decoded rows back into the
original sample-major array; no entry gather or permutation is involved. The
sample count and entry stride retain their full attribute meaning. Opt-in encoder
searches may also vary legal entropy and high/low bit-split choices within the
already supported ranges. Neither option changes the encoding ID or model IDs.

Attribute IDs and shapes are named in `core/include/vgs/vgscodec.h` and `attributeName()`. IDs 1..12
are shared (dictionaries, LUTs and motion samples); IDs 32..46 are group attributes, and 47 and 48 the optional ones below.
IDs 13..18 and 49..64 belong to encoding 2, IDs 19..25 and 72..81 to encoding 3 (64..70 are taken by the temporal experiment), and each set is refused in any other encoding. Their interpretation,
quantized field widths, quaternion ordering and reconstruction arithmetic are defined
by the source format, whose semantics this import profile retains unchanged. The
normative statement of them here is `core/src/vgsframe.cpp`, which is the code every
reader runs; a reader does not parse a .mint and does not need that format's document.

### Opacity scales

Attribute 47, `opacity_scales`, optional: one byte per splat in its group, constant over
the chunk, that multiplies the splat's opacity (after the residual stages are summed and
clamped) by `2^(-code/16)` - 1 at code 0, about 1.6e-5 at 255, in steps of 4.4%. Opacity is
otherwise a sum of entries in tables shared by many splats, so this is how one splat's
opacity is lowered alone.

It is written when a capture trained with anti-aliasing is baked for renderers that do not
compensate: every splat's scales grow to `sqrt(s^2 + b^2)` for a world size `b` (about the
renderer's 0.3 px^2 low-pass at a chosen viewing distance), which the scale table takes
exactly, and its opacity falls by the growth of its two largest axes, which this attribute
carries. Such a capture no longer has the anti-aliasing render hint. A reader that does not
know the attribute skips it and draws the capture as it was before baking: thin splats at
full opacity.

### Normals

Attribute 48, `normals`, optional: every splat's outward surface normal, for renderers that
light splats. A Gaussian has no normal of its own; renderers that light splats derive one
from the shortest axis, which faces into the subject for about half of them and does not
follow the surface at all on near-round ones. The editor computes normals at export with
cameras all around the splats (see editor/README.md) and stores them here; how, in its export
metadata (`normals`: `mode` NORMAL or FINE and the method's `version`), so that a later export
of the file can keep them where nothing that decides them changed.

Two bytes per splat in its group, constant over the chunk, descriptor kind 1 (u8), family 3
(channels), two channels: the normal is in the splat's own frame, so it turns with the
splat and one code serves every sample. The frame is the splat's axes ordered by their
`scale_indices`, smallest first, ties to the lower axis: call them `s` (shortest), `m` and
`l`. With the normal's components `x = n.m`, `y = n.l`, `z = n.s`:

- `sum = |x| + |y| + |z|`, `u = (x + y) / sum`, `v = (x - y) / sum`, both in [-1, 1];
- byte 0 is `round((u + 1) / 2 * 255)`;
- byte 1 is `round((v + 1) / 2 * 127) << 1`, with bit 0 set when `z < 0`.

A reader inverts it: `u` and `v` from the codes, `x = (u + v) / 2`, `y = (u - v) / 2`,
`z = max(0, 1 - |x| - |y|)` negated when bit 0 is set, normalised, then rotated by the
splat's rotation at the instant (after the chunk's motion, see below). The error is under a
degree. Flat splats, most of a capture, have their normal on the shortest axis, which this
frame puts at the pole: their codes are `128` and `128` or `129`, a few values the entropy
coder takes for a handful of bits per splat. `vgs::encodeNormal` and `vgs::decodeNormal` in
`core/include/vgs/vgscodec.h` are the reference. A reader that does not know the attribute
skips it and lights the capture as before, by the shortest axis.

### Clusters

Attributes 26, `cluster_boxes`, and 82, `cluster_ids`, optional and always together, in every
encoding: the chunk's records split into clusters of neighbours, each with the box its live
positions stay inside over the whole chunk. A renderer culls, bins and depth-sorts a few hundred
boxes instead of every splat, and the boxes of several captures, static or not, sort against
each other. A record is a splat in encodings 0 and 2 and a track in encoding 3; records are
numbered across the chunk's splat groups in stored order.

- `cluster_boxes`, layer 0, group 0 (shared), descriptor kind 2, width 4, fields `16 16`:
  seven u32 rows per cluster, its record count, then the f32 bits of `minX minY minZ maxX maxY
  maxZ`. The counts add up to the chunk's records. A cluster with nothing alive in the chunk
  has its minimum above its maximum (`FLT_MAX`, `-FLT_MAX`). At most 65,536 clusters.
- `cluster_ids`, layer 0, one per splat group, descriptor kind 1, family 3, two channels: every
  record's cluster, low byte then high byte. Each cluster gets exactly its count of records.

The boxes hold positions only: a renderer adds each splat's own reach. The encoder splits the
records at the median of the longest side of their box, positions taken where each first
shows, until no more than `clusterRecords` (256 by default, 16 to 1024) are left, and stores
each cluster's records along a Morton curve inside the rank runs. The boxes are measured by
decoding the chunk written, like the chunk's own bounds. A reader that finds counts or ids that
do not account for every record exactly ignores both attributes; nothing else depends on them.

### Motion samples

A capture can move as a whole - a performer walking across a set, say - without that
motion being baked into every splat. Baking it is not possible in this encoding without
a block per frame: residual positions already use all four terms per splat, and a
rotation would turn the static SH dictionaries temporal. So the motion is stored as it
is, and readers apply it.

`motion_samples`, attribute 12, is a shared attribute in group 0 and the base layer. It
holds one sample at each of the chunk's sample points, `intervals + 1`, each eight
little-endian f64: translation `tx ty tz`, a unit rotation quaternion `qx qy qz qw` and a
uniform scale `s`. Its descriptor is fixed: kind 2 (packed words), family 0, width 8,
fields `16 16 16 16`, `totalRows = samples * 8`; entropy coding is lossless on it like on
everything else. A rotation is a unit quaternion to within 1e-6 and is renormalised; the
scale lies in (0, 1e6]; every value is finite. Anything else is refused.

A splat at local position `p` is drawn at `t + s * R(q) p`; its rotation becomes
`q * q_splat`, its scale `s * scale`, and its higher-order spherical harmonics are those
of the rotated function, `f'(d) = f(R^T d)`. Between samples `a` and `b`, at the same
fraction every other attribute uses, translation and scale are interpolated linearly and
rotation spherically along the shorter arc (linearly and renormalised when their dot
product is at least 0.9999995, about 1e-3 rad apart). `core/src/vgsframe.cpp` is the normative implementation: FrameDecoder
applies all of it, so a reader of frames sees the moved capture. A renderer that
evaluates stored attributes itself applies the motion as a model matrix and evaluates
the harmonics with the view direction rotated by `R^T`.

The policy for attribute 12 is never optional. A reader that does not know it refuses
the capture, by the rule for unknown attributes above, instead of playing it in place.
When the header declares it, every chunk carries it; a chunk without it is refused.
Captures that do not move do not declare it and are unchanged. Chunk and capture bounds
are where the capture is after its motion: measured at the samples, and widened by the
largest distance the interpolated motion can take a splat off the chord between two
samples, so they still hold every position.

The header's `motionType` and `movingSpeed` are unrelated hints and stay reserved. MINT
has no equivalent, so a moving capture cannot be written as one.

## Encoding 2: splats with a life and a rigid motion

**Status: draft.** Nothing here is implemented yet; the section fixes the bytes so the
importer, the decoder and the players can be written against it. It may still change
before the first reader ships, and files written to a draft are not kept compatible.

Encoding 0 stores each chunk as its own set of splats with sampled trajectories, so a
splat that lives three seconds is stored three times, and its path once per sample.
Encoding 2 stores every splat **once, for its whole life**: a centre time `μ`, a temporal
width `σ` and a rigid-body motion over that life in 17 numbers, the motion model of TRiGS
(*Temporal Rigid-Body Motion for Scalable 4D Gaussian Splatting*, arXiv 2604.00538). Its
static attributes are quantised the way SOG v2 quantises them. It is the representation of
Animated SOG (`.asog`, v1), and a `.asog` imports into it without changing a single
quantised value. On `rubloff-6s.asog` the same integers took 11.89 MB in VGS pages
against 12.39 MB in the source's zlib streams, measured with the best codec per channel
and page; the attribute layout below still has to be measured by the importer.

What changes against encoding 0, and nothing else does:

- The header says `encoding` 2 and `coordinates` 2, and `maxResidentRecords` at offset
  192.
- Chunk index entries are 88 bytes: `liveUntilTick` follows the box.
- One **shared dictionary** extra (type 6) holds what every chunk needs: codebooks, the
  SH palette, dequantisation parameters and the clip table.
- Chunks hold splat groups only, with the attributes below, and no dictionary group.
- There is no temporal SH layer: a splat has one colour for its whole life.

Signature, metadata, extras, policies, layers, page records, codecs and digests are those
of every other `.vgs`.

### Lives and residency

A splat is stored in the chunk where its visible life begins: the chunk whose ticks
contain the earliest instant it is visible, or the earliest instant its clip is active if
it is static. A chunk therefore no longer stands for its own interval only: its splats
may still be alive after it ends. Its entry says until when, as `liveUntilTick`
(exclusive). Chunk `k` is **resident** at capture time `t` seconds when

    startTick_k * T <= t < liveUntilTick_k * T,        T = timeNumerator / timeDenominator

and the frame at `t` is every splat of every chunk resident at `t`, chunks in table order,
splats in stored order, each evaluated at `t` as below. A splat whose weight there is zero
is inactive. Reaching an instant costs the chunks resident at it, which the chunk table
names without fetching anything; no chunk has to be decoded to decode another.

The writer guarantees that every splat with a non-zero weight at `t` is in a chunk
resident at `t`. Residency may be longer than that (a resident splat with weight zero is
merely inactive), so an encoder rounds lives outwards. A splat is visible while its
temporal weight is positive, which is `|t_clip − μ| < σ √(2 ln 20) ≈ 2.4477 σ`, and while
its clip is active.

Rules a reader checks:

- `startTick < liveUntilTick <= durationTicks` for every chunk.
- `maxResidentRecords`, the largest number of splat records resident at one tick, equals
  the maximum over ticks of the sum of `splats` over the chunks resident there; the reader
  computes it from the table and refuses a header that disagrees. It sizes the buffers of
  a player that keeps every resident chunk on the GPU. `maxChunkSplatRecords` keeps its
  meaning, and `maxSplatsPerFrame` counts splats with a positive weight at a tick.
- Each splat group's first reserved u64 is the group's own `liveUntilTick`, no later than
  its chunk's, and the chunk's is the latest of its groups'. An encoder may split a chunk's
  splats into groups by when they die, so a player can release a group early; a reader
  that does not want to keeps the whole chunk until the chunk's tick.

The chunk box holds every position its splats take while resident, not only during the
chunk's own ticks. The motion is not linear between ticks, so the writer measures it at
four instants per tick and pads by the largest step between two consecutive ones. The
header box is the union of the chunk boxes. All bounds are in displayed space (see
*Coordinates*).

When the capture loops, playback time wraps to 0 and residency follows it: nothing of the
end of the timeline is resident at its start. A splat that is never visible is not stored.

### Shared dictionary

Extra type 6, format 1, exactly one, required with encoding 2 and refused with any other.
Its bytes are a chunk payload as *Chunk directory* describes: a `VCHK` directory with one
group of type 0, then its pages sorted by layer, each with its CRC. Its digest is in the
signed extras table like any extra's. A reader fetches it once, right after opening; it
is a few hundred kilobytes, mostly the SH palette.

The group's `static SH entries` count is the palette size `K` (0 without SH). Every other
count, the f64 fields and both reserved words are zero; `splats` and `intervals` are zero.

| ID | Name | Layer | Rows | Descriptor | Holds |
|---:|---|---:|---|---|---|
| 13 | `rigid_parameters` | 0 | 17 | kind 2, width 8, `16 16 16 16` | f64 values, below |
| 14 | `rigid_scale_book` | 0 | 256 | kind 2, width 4, `16 16` | f32 log scales |
| 15 | `rigid_sh0_book` | 0 | 256 | kind 2, width 4, `16 16` | f32 DC coefficients |
| 16 | `rigid_shn_book` | 1 | 256 | kind 2, width 4, `16 16` | f32 higher-order coefficients |
| 17 | `rigid_sh_palette` | 1 | `K * coeffs` | kind 1, 3 columns | u8 index into `rigid_shn_book`, R G B |
| 18 | `rigid_clips` | 0 | `clips * 8` | kind 2, width 8, `16 16 16 16` | i64 ticks, below |

`coeffs` is 3, 8 or 15 for `shDegree` 1, 2 or 3. Row `k * coeffs + j` of the palette is
coefficient `j` of entry `k`, in the INRIA order of `shBasis` 1 (band by band, `m` from
`−l` to `l`). Lowering the degree at import keeps the first `coeffs` coefficients of every
entry.

`rigid_parameters`, in order: position minimum `x y z` (0–2), position maximum `x y z`
(3–5), `muScale` (6), `logSigmaMin` (7), `logSigmaMax` (8), `logSigmaBits` (9), `qp`
(10), `qa` (11), `sm` (12), `midO` (13), `midG` (14), `mrefSamples` (15), `rMin` (16).
Every value is finite; minimum <= maximum on each axis;
`muScale`, `qp`, `qa`, `sm`, `midO`, `midG` and `rMin` are positive; `logSigmaBits` is
an integer 1 to 16; `logSigmaMin <= logSigmaMax`; `mrefSamples` is an integer 2 to 64.

`rigid_clips`: per clip, in order, `offsetTicks` (signed, two's complement; clip-local
time is `t − offsetTicks * T`), `activeStart`, `activeEnd`, `coreStart`, `coreEnd`,
`fadeIn`, `fadeOut` and a zero. All are ticks on the capture's timeline, except the two
fades, which are lengths. The file declares 1 to 32,767 clips. A reader refuses a clip
unless `0 <= activeStart <= coreStart <= coreEnd <= activeEnd <= durationTicks`, both
fades are non-negative, `coreStart − fadeIn >= activeStart` and
`coreEnd + fadeOut <= activeEnd`.

### Splat attributes

Every chunk has one or more splat groups (type 1, flags 0, `intervals` equal to the
chunk's, every dictionary count, `meshSamples` and the f64 fields zero, first reserved
word `liveUntilTick`, second zero). Every group carries all of these, one row per splat,
none optional. A value in brackets is a range the reader checks.

| ID | Name | Layer | Descriptor | Fields per splat |
|---:|---|---:|---|---|
| 49 | `rigid_positions` | 0 | kind 2, width 8, `16 16 16 16` | `qx qy qz`, 0 |
| 50 | `rigid_rotations` | 0 | kind 1, 4 columns | `a b c`, `mode` [0..3] |
| 51 | `rigid_scales` | 0 | kind 1, 3 columns | index into `rigid_scale_book` per axis |
| 52 | `rigid_colors` | 0 | kind 1, 4 columns | index into `rigid_sh0_book` per channel, opacity |
| 53 | `rigid_sh_labels` | 1 | kind 2, width 4, `16 16` | palette entry [< K], 0 |
| 54 | `rigid_times` | 0 | kind 2, width 8, `16 16 16 16` | `qμ` low 16 bits, `qμ` high 16 bits, `qσ` [< 2^logSigmaBits], 0 |
| 55 | `rigid_anchors` | 0 | kind 2, width 8, `21 21 21 1` | zigzag `qa x y z`, 0 |
| 56–58 | `rigid_omega0..2` | 0 | kind 2, width 8, `21 21 21 1` | zigzag control point `O_k`, `x y z`, 0 |
| 59–63 | `rigid_g0..4` | 0 | kind 2, width 8, `21 21 21 1` | zigzag `G_j` [< 2^40] across the fields, low bits first |
| 64 | `rigid_flags` | 0 | kind 2, width 4, `16 16` | bit 0 static, bits 1–15 clip [< clips], 0 |

Zigzag is `z = (v << 1) ^ (v >> 63)`, decoded `v = (z >> 1) ^ −(z & 1)`. Fields marked 0
are zero and the reader refuses anything else. Without SH (`shDegree` 0), attributes 16,
17 and 53 are absent along with layer 1. Groups may use any family the descriptor kind
allows; the policy names it, as for every attribute. Splat order inside a group is the
encoder's (Morton order over positions is the default) and a reader must not rely on it.

### Evaluating a splat

At capture time `t`, for a splat of clip `c`, with `P` the shared parameters. A reader
computes in double precision what it uses as reference. A renderer may use less, as the
GPU does.

Clip weight, from the clip's ticks converted to seconds:

    0                                              t < activeStart or t >= activeEnd
    smoothstep((t − (coreStart − fadeIn)) / fadeIn)   fadeIn > 0 and t < coreStart
    smoothstep((coreEnd + fadeOut − t) / fadeOut)     fadeOut > 0 and t >= coreEnd
    1                                              otherwise,  smoothstep(x) = x²(3 − 2x), x clamped to [0, 1]

A splat whose clip weight is zero is inactive. Otherwise, with `t_c = t − offsetTicks * T`:

    position   v = min + q / 65535 * (max − min),  x = sign(v) * (e^|v| − 1)     per axis
    rotation   r_i = (q_i / 255 − 0.5) * √2 for a, b, c; they are the components w x y z
               without the one at `mode`, which is √max(0, 1 − Σ r_i²)
    scale      exp(rigid_scale_book[q]) per axis
    colour     0.5 + 0.28209479177387814 * rigid_sh0_book[q] per channel
    opacity    q / 255, times the temporal weight, times the clip weight
    SH         coefficient j, channel ch: rigid_shn_book[palette[label * coeffs + j][ch]]

A static splat (flag bit 0) has temporal weight 1 and stays where it is. A dynamic one:

    μ = (qμ_low + 65536 qμ_high) / muScale
    σ = exp(logSigmaMin + qσ / (2^logSigmaBits − 1) * (logSigmaMax − logSigmaMin))
    Δt = t_c − μ,   weight = max((exp(−½ (Δt/σ)²) − 0.05) / 0.95, 0)
    L = sm * σ
    a = q_anchor * qa / 1000
    step_O = (qp / 1000) / max(|x − a|, rMin)
    O_k = q_O_k * step_O * wO_k / L,                    wO = (1, midO, 1)
    m_ref = max(min over s = 0 .. mrefSamples−1 of |Σ_k b_k(s / (mrefSamples−1)) O_k L|, 1e-9) * qp / 1000
    G_j = q_G_j * m_ref * wG_j / L²,                    wG = (1, midG, midG, midG, 1)

and, with zero weight the splat is inactive, otherwise:

    τ  = clamp((t_c − (μ − 2σ)) / (4σ), 0, 1),   b0 = (1−τ)², b1 = 2(1−τ)τ, b2 = τ²
    ω  = b0 O_0 + b1 O_1 + b2 O_2
    g  = b0² G_0 + 2 b0 b1 G_1 + (b1² + 2 b0 b2) G_2 + 2 b1 b2 G_3 + b2² G_4
    a⊥ = a − (a·ω / |ω|²) ω    when |ω|² >= 1e-8, otherwise a
    w  = ω Δt,   v = (g / max(|ω|², 1e-24)) ω Δt,   θ = |w|
    A = sin θ / θ,  B = (1 − cos θ) / θ²,  C = (θ − sin θ) / θ³     (1, ½, ⅙ when θ < 1e-6)
    r  = x − a⊥
    x' = r + A (w × r) + B w × (w × r) + a⊥ + v + B (w × v) + C w × (w × v)
    q' = q(w) ⊗ q,   q(w) = (xyz = w sin(θ/2) / θ, w = cos(θ/2))     (xyz = w / 2 when θ < 1e-6)

This is the Animated SOG v1 reference (its `docs/format.md`, sections 3.3 and 4), and
`m_ref` is computed from the dequantised `O_k` exactly as its encoder computes it.

### Coordinates

Coordinates 2 is the TRiGS/COLMAP convention the values are quantised in: y down. The
capture is displayed rotated 180° about z: `(x, y, z) → (−x, −y, z)`, rotations
pre-multiplied by `(x 0, y 0, z 1, w 0)`, and each higher-order SH coefficient of order
`m` multiplied by `(−1)^|m|`. FrameDecoder applies all of it, so a reader of frames gets
the space of coordinates 1. A renderer that evaluates the stored attributes applies
`diag(−1, −1, 1)` as part of its model matrix and evaluates the harmonics with the view
direction mirrored the same way. The flip is applied rather than baked in because baking
it would change the SH codebook's values and lose the lossless import.

### Import from Animated SOG

`.asog` v1 → encoding 2 maps stream for stream, the quantised integers unchanged, with its
streams' delta and byte-plane coding undone first:

| `.asog` | VGS |
|---|---|
| `means.mins/maxs`, `mu`, `logsigma`, `motion` | `rigid_parameters` |
| `scales`, `sh0`, `shN` codebooks | `rigid_scale_book`, `rigid_sh0_book`, `rigid_shn_book` |
| `shpalette` | `rigid_sh_palette` |
| `clips` (`global`, `local`, `render.fade*Frames`) | `rigid_clips`, frames as ticks |
| `means`, `quats` + `quatmode`, `scales`, `sh0` + `opacity`, `shlabels` | 49–53 |
| `mu` + `logsigma`, `anchor`, `omega`, `g`, `flags` | 54–64 |
| `audio` | audio extra (type 3), `startTick` 0 |
| `timeline.frameRate`, `totalFrames` | timebase, `frameCount`, `durationTicks` |

The importer refuses what v1 forbids (static splats in a global group), a frame rate the
timebase cannot hold exactly, and any value outside the ranges above, rather than clamp
it. A `fadeCurve` other than smoothstep is imported as smoothstep, which is how every v1
player shows it, with a warning. A chunk lasts 30 ticks unless told otherwise.

## Encoding 3: bones and tracks, lossy

**Status: draft.** `core/src/vgstracks.cpp` reads it (FrameDecoder, so every reader of
frames plays it) and `core/src/vgslossy.cpp` writes it (`vgsencode --lossy`,
`EncodeOptions::lossy`, `lossyChunk` for providers). On the GPU, vgsbridge packs its chunks
(`vgsb_packed_chunk.encoding` 3, API 6) and the Unreal plugin evaluates them
(`VGSTracks.usf`); the web decoder hands a packed chunk's track model to JavaScript
(`chunkTracks`, `vgs_chunk_tracks`), which the web viewer evaluates in its shaders. The
editor's packed viewport does not yet, and `isLossy()` tells such a renderer to ask for
frames. Files written to a draft are not kept
compatible.

Encodings 0 and 2 keep what their source holds. Encoding 3 is what a writer chooses when it
saves **lossy**: under half the size of the same capture in encoding 0, at a visible but
small loss, and cheaper to play. On `ani_baila` (3 s, about 100,000 live splats per frame)
it measured 12.5 MB against 27.5 MB (46%) before own bones (below; 15.1 MB with them), PSNR 36.3 dB on the subject and 45.4 dB over
the image against the encoding-0 frames, live splats within 0.8 mm of the source's (median;
2.6 mm at p90). Opening a chunk costs about what encoding 0's does (37 against 43 ms on one
thread), and a frame with SH 13.5 against 15.1 ms. Nothing in it is trained: the encoder
fits it to the frames of an encoding-0 capture by least squares, about 6 s per chunk.
(Linking tracks across chunks saved another 18% in a prototype, but made chunks depend on
earlier ones; it was measured and left out.)

A chunk stands alone, as in encoding 0: no chunk needs another, and the chunk table, entries
of 80 bytes, means what it always means. Inside a chunk, every splat record of the source
becomes one **track** with the same life, and the motion of all of them is carried by a few
thousand **bones**, rigid bodies with a pose at every sample:

- a track rides one bone: its position is a fixed point in the bone's frame, its rotation a
  fixed rotation in that frame times a slow residual rotation;
- its opacity, colour and residual rotation are uniform B-splines over the chunk's samples,
  a handful of coefficients for the whole life, or one value when it barely changes;
- its scale and higher-order SH are one value for the life, from codebooks shared by the
  chunk.

What changes against encoding 0: the header says `encoding` 3 (`coordinates` 1, 80-byte
chunk entries, the 64 reserved bytes zero), and a chunk holds the attributes below instead of
the trajectory ones. There is no temporal SH layer. Signature, metadata, extras, motion
samples, policies, page records, codecs and digests are those of every other `.vgs`.

### Chunk dictionary

Group 0 has type 0, flags 0, `splats` 0, `intervals` the chunk's, `meshSamples` 0, the f64
fields and reserved words zero. Of its counts, the first (static SH entries) is the SH
palette size `P` (0 without SH), the sixth (position trajectories) the bone count `K`
(1 to 65,536), and the rest zero. `S = intervals + 1` is the chunk's sample count.

| ID | Name | Layer | Rows | Descriptor | Holds |
|---:|---|---:|---|---|---|
| 19 | `track_parameters` | 0 | 10 | kind 2, width 8, `16 16 16 16` | f64 values, below |
| 20 | `bone_rotations` | 0 | `K * S` | kind 2, width 8, `21 21 21 1` | zigzag steps of the rotation vector, `x y z`, 0 |
| 21 | `bone_positions` | 0 | `K * S` | kind 2, width 8, `21 21 21 1` | zigzag steps of the origin, `x y z`, 0 |
| 22 | `track_scale_book` | 0 | 1..256 | kind 2, width 4, `16 16` | f32 log scales |
| 23 | `track_color_book` | 0 | 1..256 | kind 2, width 4, `16 16` | f32 colour values |
| 24 | `track_shn_book` | 1 | 1..256 | kind 2, width 4, `16 16` | f32 higher-order coefficients |
| 25 | `track_sh_palette` | 1 | `P * coeffs` | kind 1, 3 columns | u8 index into `track_shn_book`, R G B |

`track_parameters`, in order: `qLocal` (0), `qBoneRotation` (1), `qBonePosition` (2),
`qRotation` (3), and for the rotation, opacity and colour splines in turn their degree and
knot spacing in samples (4–9). The four steps are finite and positive; degrees are 1 or 2,
spacings integers 1 to 255.

Bone rows are bone-major, sample-minor: row `b * S + s`. Each holds the step from the
previous sample, the first sample's from zero, so bone `b`'s integer rotation vector at
sample `s` is the sum of its rows 0..s, times `qBoneRotation` radians, and its origin the
same sum of `bone_positions` times `qBonePosition`. Every summed integer stays within ±2^40.
The palette is laid out as in encoding 2: row `k * coeffs + j` is coefficient `j` of entry
`k`, `coeffs` being 3, 8 or 15 for `shDegree` 1, 2 or 3. Without SH, attributes 24, 25 and
81 are absent along with layer 1.

### Track attributes

Splat groups have type 1, flags 0, `intervals` the chunk's, every count, `meshSamples`, the
f64 fields and reserved words zero; `splats` is the number of tracks. One row per track:

| ID | Name | Layer | Descriptor | Fields per track |
|---:|---|---:|---|---|
| 72 | `track_lives` | 0 | kind 1, 2 columns | first interval `b`, end `e` [`b < e <= intervals`] |
| 73 | `track_bones` | 0 | kind 2, width 4, `16 16` | bone [< K], 0 |
| 74 | `track_locals` | 0 | kind 2, width 8, `21 21 21 1` | zigzag position in the bone's frame, `x y z`, 0 |
| 75 | `track_rotations` | 0 | kind 1, 4 columns | `a b c`, `mode` [0..3] |
| 76 | `track_scales` | 0 | kind 1, 3 columns | index into `track_scale_book` per axis |
| 77 | `track_modes` | 0 | kind 1, 1 column | bit 0 rotation, bit 1 opacity, bit 2 colour constant; others 0 |
| 81 | `track_sh_labels` | 1 | kind 2, width 4, `16 16` | palette entry [< P], 0 |

and one row per spline coefficient, tracks in stored order and each track's coefficients in
order:

| ID | Name | Layer | Descriptor | Fields per coefficient |
|---:|---|---:|---|---|
| 78 | `track_rotation_coefs` | 0 | kind 2, width 8, `21 21 21 1` | zigzag rotation vector, `x y z`, 0 |
| 79 | `track_opacity_coefs` | 0 | kind 1, 1 column | opacity × 255 |
| 80 | `track_color_coefs` | 0 | kind 1, 3 columns | index into `track_color_book`, R G B |

A track's spline of degree `d` and spacing `k` has one coefficient when its mode bit is set,
and otherwise `floor(e / k) − floor(b / k) + d + 1`, the uniform B-splines that are not zero
somewhere on the samples `b..e` it is drawn on; their sum over the group is the coefficient
arrays' row count, which the reader checks. The optional normals (attribute 48) may follow a
splat group, one row per track, defined in the track's own frame exactly as in encoding 0.
Track order inside a group is the encoder's (by bone, then along a Morton curve through the
local positions, is the default) and a reader must not rely on it.

### Evaluating a track

At sample time `u` in the chunk (`u = normalised time × intervals`), interval
`i = min(floor(u), intervals − 1)` and fraction `f = u − i`, as for encoding 0. A track is
active when `b <= i < e`; an inactive one keeps its index and is not drawn. For an active
track on bone `β`, in double precision in the reference:

    bone pose at sample s   q_s = exp(qBoneRotation × R[β, s]),  o_s = qBonePosition × T[β, s]
    bone pose at u          q = slerp(q_i, q_{i+1}, f) along the shorter arc,  o = o_i + f (o_{i+1} − o_i)
    position                o + rotate(q, qLocal × local)
    rotation                q ⊗ base ⊗ res(r(u)),   r(u) = qRotation × spline(rotation coefs, u)
    scale                   exp(track_scale_book[index]) per axis
    opacity                 clamp(spline(opacity coefs, u) / 255, 0, 1)
    colour                  spline(track_color_book[index] per channel, u); DC = (colour − 0.5) / 0.28209479177387814
    SH                      coefficient j, channel ch: track_shn_book[palette[label * coeffs + j][ch]]

`exp(v)` is the unit quaternion of rotation vector `v`: `xyz = v sin(θ/2) / θ`,
`w = cos(θ/2)`, `θ = |v|` (`xyz = v / 2` when `θ < 1e-12`). `res(v)` is the quaternion
`(v / 2, 1)` normalised, a rotation by about `|v|` for the small residuals tracks carry
and no trigonometry per track and frame; an encoder takes `v = 2 xyz / w` with `w > 0`. `base` is the quaternion
`w x y z` whose components other than the one at `mode` are `r = (code / 255 − 0.5) √2` for
`a b c` in order, and the one at `mode` `√max(0, 1 − Σ r²)`. Slerp falls back to
normalised linear interpolation when the two quaternions' dot product is at least
0.9999995.

A spline with one coefficient is that value everywhere. Otherwise, with `x = u / k`,
`j0 = floor(b / k) − d` and coefficients `c_0 .. c_n`,

    spline(c, u) = Σ_m c_m N_d(x − j0 − m)
    N_1(x) = x on [0, 1), 2 − x on [1, 2), 0 elsewhere
    N_2(x) = x² / 2 on [0, 1), (−2x² + 6x − 3) / 2 on [1, 2), (3 − x)² / 2 on [2, 3), 0 elsewhere

over each component, where a colour coefficient is first replaced by its book value. Motion
samples, when the capture has them, apply on top of all of this as in encoding 0.

### Writing one

The encoder reads an encoding-0 capture, chunk by chunk, at its samples:

1. **Bones.** `K` centres by k-means over the records' positions at the middle of their
   lives; each record starts on its nearest. Then a few rounds of: per sample, the rigid pose
   of every bone by weighted Kabsch over the records on it that are alive; per record, its
   position in its bone's frame averaged over its life, and the bone among the few nearest
   whose poses reproduce its path best. Poses are quantised, the origin as the bone centre.
2. **Tracks.** Rotation relative to the bone at mid-life as the base, the rest a rotation
   vector; opacity, colour and that rotation vector fitted by least squares on the samples
   of the life, with a small ridge towards the life's mean, a constant when no sample
   deviates from the mean by more than a tolerance.
3. **Own bones.** Each track is evaluated as a reader will, quantised; one whose centre's
   distance plus farthest axis tip (three standard deviations), worst over its life, times
   its highest opacity exceeds a tolerance gets a bone of its own, posed as the track is at
   every sample, and is fitted again on it. These are mostly large splats on cloth that turn
   faster than a spline every 32 samples follows; without them their tips stuck out of the
   surface by centimetres.
4. **Codebooks.** Scale and colour books by Lloyd iterations over all values of the chunk;
   SH as the life's mean per record, clustered into a palette whose coefficients go through
   the SH book.

The measured configuration: 2,048 bones, `qLocal` 0.1 mm, `qBonePosition` 0.2 mm,
`qBoneRotation` 0.05°, `qRotation` 0.5°; rotation degree 2 every 32 samples, opacity degree 1
every 8, colour degree 1 every 16; constant below 3°, 0.04 opacity and 0.03 colour; own
bones above 10 mm; a 4,096-entry SH palette. Own bones took `ani_baila` from 47% to 55% of
encoding 0 (about 5,000 of 118,000 tracks in its first chunk) and `arabs` from 35.6% to 36.0%.

## Reading and writing one

Writing is a handful of setters and a call. There is no setter for the identifier: it is
derived from the metadata and the contents when the file is written, so two exports of the
same take agree and two different takes never collide.

```cpp
#include "vgsencoder/vgsencoder.h"

vgsenc::Encoder encoder;
encoder.setInputFile("boxing.mint");
encoder.setCoding(vgsenc::Coding::Compressed);   // or Uncompressed: still a .vgs
encoder.setSphericalHarmonicDegree(2);
encoder.setAuthor("SMN|The4DSCanner");
encoder.setPlaybackMode(vgsenc::PlaybackMode::PingPong);   // Loop unless set
if (!encoder.write("boxing.vgs"))
  fprintf(stderr, "%s\n", encoder.lastError().c_str());
```

Reading is an open and a seek. Opening authenticates: if the object exists, the structure,
metadata and chunk table came from the authoring pipeline unaltered.

```cpp
#include "vgsdecoder/vgsdecoder.h"

vgsdec::Capture capture = vgsdec::Capture::openFile("boxing.vgs");
const vgsdec::Frame &frame = capture.setTime(1.5);
// capture.frameRate(), capture.playbackMode() and the rest of the header are getters.
```

From the command line:

```sh
vgsencode capture.mint capture.vgs --sh 2 --author "SMN|The4DSCanner"
vgsencode capture.mint capture.vgs --uncompressed
vgsencode capture.mint capture.vgs --playback pingpong   # once, loop (default) or pingpong
vgsinfo capture.vgs
vgsexport capture.vgs frames/        # the whole timeline as a .ply sequence
```

In a browser, the same decoder compiled to WebAssembly:

```js
import { VgsCapture } from './vgs.mjs';

const capture = await VgsCapture.open('boxing.vgs');
const frame = await capture.setTime(1.5);
```

Nothing about the format is implemented twice. The browser runs the same C++ as the native
library, so there is no second parser to keep in step and, in particular, no second
implementation of the part that decides whether a file is genuine.

## Playing one in real time

Two costs decide whether a host keeps up, and they are different questions.

**Evaluating a frame** happens every frame. For a quarter of a million splats it takes
about 16 ms without spherical harmonics and about twice that with them - so a renderer
that evaluates colour detail on the GPU, which is most of them, spends about half a frame
at 30 fps and has the rest for everything else.

**Decoding a chunk** happens once per chunk, roughly once a second, and takes about
200 ms. Paid on the frame that arrives at the chunk, it is a dropped frame every second no
matter how early the bytes were downloaded. `Capture::prepare` decodes it a few
milliseconds at a time instead, so a player spreads it across the second before:

```cpp
// once a frame, after drawing, with the time left over
capture.prepare(capture.chunkAt(now + 1.0), 8);
```

Measured on a 7-second capture of 247k splats, that turns the chunk-boundary frames from
202 ms into 16 ms - ordinary frames. A budget below about 7 ms per frame does not finish
in time and the boundary is a dropped frame anyway.

A `Capture` belongs to one thread. Run it on its own and let the renderer draw the last
frame that was ready, rather than wait for the next one; the display then runs at its own
rate whatever the decoder is doing, which is what makes playback look smooth.

## Verification

The suite covers the format rather than the code paths that happen to exist: exact source
attributes after a round trip, raw mode, layer filtering, truncation at every boundary,
digest failures, cancellation, and all 65,536 f16 bit patterns.

Three of them are about the guarantees rather than the bytes. A tamper suite alters the
header, the metadata, each table and a chunk directory in turn and requires every one to
be refused with exactly `invalid 4dgs capture`. A leak test scans the built decoder
library, the tools and the WebAssembly module for the signing key and fails if it finds
it. And the WebAssembly decoder is run against the native one over the same capture, so
the two cannot drift apart unnoticed.

```sh
ctest --test-dir build_win64 -C Release --output-on-failure
```

Tests that need a capture are skipped unless one is supplied: configure with
`-DVGS_TEST_MINT=/path/to/capture.mint`.
