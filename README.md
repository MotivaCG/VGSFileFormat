<div align="center">

<img src="docs/logo.png" alt="The4DScanner" width="150">

## VGSFileFormat

**The VGS container: `.vgs` (Video Gaussian Splatting) and `.pgs` (Plain Gaussian Splatting, static)**

</div>

---

The format, the encoder that writes it, the decoder that reads it, and the tools that
exercise both.

A capture is a 4D Gaussian splat recording: a timeline of frames, each a few hundred
thousand splats, stored so that a player can fetch and decode one chunk of time at a
request. Every file carries what it is (title, author, project, take, studio, copyright,
tags) and an Ed25519 signature over its whole structural region, so a reader knows a file
is genuine after about a kilobyte, before any of the payload has been fetched.

[FORMAT.md](FORMAT.md) describes the bytes. This file describes the projects and how to
build them.

## Licensing

Licensing is specific to each component; access to this repository does not
grant a general right to use, modify or distribute its contents.

- [VGS Encoder](encoder/LICENSE.md) and [VGS Editor](editor/LICENSE.md) (with the PGS
  Editor in `pgseditor/`) are
  proprietary commercial software owned by **Víctor M. Feliz**. **ScanMeNow**
  and **The4DScanner** have only the internal-use permission stated in those
  licences, with no ownership, sale, redistribution or sublicensing rights.
  Other uses require Víctor's prior written authorisation and compliance with
  the applicable agreement's fees and payment conditions.
- [VGS Decoder](decoder/LICENSE.md) is proprietary but free to use, including
  commercially, and may be integrated and redistributed within end-user
  products under its licence. This permission does not cover the encoder or editor.
- The [Blender plugin](plugins/blender/vgs/LICENSE.md) is free of charge, with
  GPL-3.0-or-later Python code and an express linking permission for its
  separately licensed closed native library.
- The [Houdini plugin](plugins/houdini/LICENSE.md) is proprietary and free of
  charge, including for commercial use. Both plugins include warranty and
  liability limitations. Dependencies retain their own licences.

## Projects

    core/        the codec: container, entropy coding, frame evaluation, crypto
    encoder/     libvgsencoder  + vgsencode                   writes captures
    decoder/     libvgsdecoder  + vgsinfo, vgsplay, vgsdump, vgsexport, vgspagecost, WebAssembly
    editor/      Qt desktop editor, with its own build and installer
    viewer/      Qt desktop player, with its own build, deploy and installer (viewer/README.md)
    pgseditor/   Qt editor for static captures (.ply to .pgs: normals, gs2mesh mesh, lights),
                 with its own build, deploy and installer (pgseditor/README.md)
    tests/       the conformance and separation tests
    cmake/       package files for find_package
    logo.svg     the mark as vector art, transparent, with a small margin: the source of
                 every icon and picture of it (rendered in a browser; other SVG renderers
                 draw its blends wrong)
    logo_red.svg, logo_green.svg  the same in one colour each: the PGS editor's (red) and
                 the VGS editor's (green) icons
    logo.png     the mark, 1024 pixels, on white; docs/logo.png is a copy for documents
    logo_trans.png  the same on a transparent background
    logo.ico     the mark as a Windows icon, 16 to 256 pixels, compiled into the tools
    logo_text_trans.png  the mark with the name, transparent: light lettering above, for
                 dark backgrounds, dark below, for light ones

`core/` builds nothing on its own. It hands the other two a list of sources each, and the
lists are not the same:

| | encoder | decoder |
|---|---|---|
| container reader, entropy codec, frame evaluation | yes | yes |
| SHA-512, Ed25519 verification, public keys | yes | yes |
| container **writer**, MINT import | yes | **no** |
| Ed25519 **signing**, private key | yes | **no** |

That asymmetry is the point. The decoder is the half that ships - to a customer, to a
browser - and it cannot write a capture, because the code to do so is not in it, and could
not sign one if it could, because the private key is not in it either. `vgskeys.h` refuses
to compile unless `VGS_AUTHORING` is defined, which only the encoder target does, so the
separation is a build error rather than a convention. `tests/keyleak` checks the built
artefacts for the key bytes and fails if it finds them.

What this does **not** do is hide the format from someone who has the decoder. Anything
that can read a file teaches a determined reader how; the signature does not prevent
reading, it prevents forging. Protection here means nobody else can produce a capture that
a viewer of ours will accept - and that rests entirely on the private key.

## Building

There is one CMake project and **two build directories**. Not two projects, and nothing to
do with source control: a native library and a WebAssembly module come from two different
toolchains, and one configured build tree can only hold one of them.

    build_win64/   the static libraries and the tools, built by MSVC
    build_wasm/    the WebAssembly decoder, built by Emscripten

Each installs into its own `INSTALL/` inside itself, so the two never overwrite each other.

### The short way

```powershell
.\wasm_package.ps1
```

That builds both, installs both, and assembles `dist\vgsdecoder-<version>\` ready to hand
out - native library, headers, tools, sample source and the WebAssembly module in one
folder - plus `dist\vgsencoder-<version>\` for us. It also refuses to finish if it finds
the signing key in anything it is about to package. Use this unless you are iterating on
one of the two.

`.\wasm_package.ps1 -Shared` builds DLLs instead. `.\wasm_package.ps1 -SkipWasm` skips Emscripten.
`-EmsdkRoot <path>` points it at an emsdk somewhere other than `D:\Dependencias\emsdk`.

### Native, by hand

```powershell
cmake -S . -B build_win64 -G "Visual Studio 17 2022" -A x64
cmake --build build_win64 --config Release
cmake --install build_win64 --config Release
```

On Linux and macOS the generator and the config flag go away:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
cmake --install build
```

### WebAssembly, by hand

```powershell
emcmake cmake -S . -B build_wasm -G Ninja -DVGS_BUILD_WASM=ON
cmake --build build_wasm
cmake --install build_wasm
```

`emcmake` has to be on PATH, which an unpacked emsdk is not by default. If `emsdk_env` has
never been run - it needs an activated SDK, which a plain checkout does not have - set the
toolchain up from the folder itself:

```powershell
$env:EMSDK_ROOT = 'D:\Dependencias\emsdk'
$env:EM_CONFIG  = "$env:EMSDK_ROOT\.emscripten"
$node   = (Get-ChildItem "$env:EMSDK_ROOT\node\*"   -Directory | Select-Object -First 1).FullName + '\bin'
$python = (Get-ChildItem "$env:EMSDK_ROOT\python\*" -Directory | Select-Object -First 1).FullName
$ninja  = 'C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja'
$env:PATH = "$env:EMSDK_ROOT\upstream\emscripten;$node;$python;$ninja;$env:PATH"
```

Ninja is on that list because the Visual Studio generator cannot drive Emscripten; the
copy that ships inside Visual Studio does the job.

`VGS_BUILD_WASM=ON` skips the encoder entirely - a browser has no business holding the
signing key - and builds `decoder/wasm/` instead of the static library. See
[decoder/wasm/README.md](decoder/wasm/README.md) for the JavaScript side.

### Presets

`CMakePresets.json` holds the two builds: `win64` (Visual Studio 2022, `build_win64`) and
`wasm` (Emscripten and Ninja, `build_wasm`, which needs `EMSDK`). Their build presets
build Release and install. What is particular to one machine - where emsdk, Ninja, Qt or
the Unreal engines are, which engines to package - goes in `CMakeUserPresets.json`, which
is not committed, as presets inheriting those two:

```sh
cmake --preset win64 && cmake --build --preset win64
cmake --preset wasm-local && cmake --build --preset wasm-local
```

### Options

| option | default | |
|---|---|---|
| `VGS_BUILD_TOOLS` | `ON` | the command line encoder and the decoder samples |
| `VGS_BUILD_TESTS` | `ON` | the test programs, run with `ctest` |
| `VGS_BUILD_WASM` | `OFF` | build the WebAssembly decoder instead of the libraries |
| `VGS_BUILD_SHARED` | `OFF` | build DLLs (`.so`) exporting the C interface, instead of static libraries |
| `VGS_BUILD_PLUGINS` | `ON` | the bridge, the Blender add-on, the Houdini plugin (when Houdini is found) and the Unreal plugins assembled as source |
| `VGS_UNREAL_ENGINES` | empty | engines to build precompiled Unreal packages for, `;`-separated (`5.6;5.7;5.8;5.9`), from `VGS_UNREAL_ENGINE_ROOT` (`E:/UE_INSTALL`); rebuilt only when the plugins change |
| `VGS_BUILD_EDITOR` | `OFF` | VGS Editor (`editor/`); requires Qt 6.5+ on `CMAKE_PREFIX_PATH` |
| `VGS_BUILD_PGS_EDITOR` | `OFF` | PGS Editor (`pgseditor/`); requires Qt 6.5+ and the gs2mesh submodule |
| `VGS_BUILD_VIEWER` | `OFF` | VGS Viewer (`viewer/`); requires Qt 6.5+ |
| `VGS_BUILD_INSTALLERS` | `OFF` | target `installers` (not part of a normal build): deploys each of those built and compiles its Inno Setup 6 installer into `installers/`; with the plugins, also `VGSPlugins_installer`, one installer for the 3ds Max, Houdini and Unreal plugins (`plugins/README.md`) |
| `VGS_ENTROPY_EXPERIMENT` | `OFF` | native per-page entropy profiling and search comparison tool |
| `VGS_CACHE_BEHIND` | per target | decoded chunks kept behind the one being played |
| `VGS_CACHE_AHEAD` | per target | decoded chunks kept ahead of it |
| `VGS_CACHE_MAX_BYTES` | per target | ceiling on the decoded chunks held |
| `CMAKE_INSTALL_PREFIX` | `<build dir>/INSTALL` | where `--install` puts things |

The three cache options set where a capture starts; `setCachePolicy` overrides them at
runtime. Both builds keep one decoded chunk either side of the one being played; the
WebAssembly build adds a 192 MB ceiling, because a browser does not get to decide what
machine it runs on.

## What an install gives you

    INSTALL/
      decoder/    the half that ships
        bin/        vgsinfo, vgsplay, vgsdump, vgsexport, vgspagecost
        include/    vgsdecoder/vgsdecoder.h, vgsdecoder_c.h
        lib/        vgsdecoder.lib (.a on Linux), cmake/VGSDecoder
        examples/   the source of the five tools, with a CMakeLists.txt that builds
                    them against this very install
        LICENSE.md, README.md
      encoder/
        bin/        vgsencode
        include/    vgsencoder/vgsencoder.h, vgsencoder_c.h
        lib/        vgsencoder.lib, cmake/VGSEncoder
      blender/    vgs-blender-<version>.zip, the Blender add-on (plugins/README.md)
      houdini/    vgs-houdini-<version>-h<houdini>.zip, the Houdini plugin, when built
                  against a Houdini (plugins/houdini/README.md)

The codec's own headers are not installed. A consumer sees the encoder and decoder APIs
and nothing else, so none of the container's internals end up in somebody else's build.

Each library comes with a package file, so a consuming project needs three lines:

```cmake
find_package(VGSDecoder REQUIRED PATHS ../VGSFileFormat/build_win64/INSTALL/decoder)
add_executable(player main.cpp)
target_link_libraries(player PRIVATE VGS::Decoder)
```

The samples' source ships too, so a consumer gets working code for every part of the API
and can build it on the spot:

```bash
cd INSTALL/decoder/examples
cmake -S . -B build && cmake --build build --config Release
```

That directory refers to nothing outside the install, which makes it the shortest check
that an install is complete.

### Static or shared

Both libraries also have a flat C interface (`vgsencoder_c.h`, `vgsdecoder_c.h`) for
callers that will not link a C++ runtime: a plugin ABI, a language binding, a host
application built with a different compiler.

`-DVGS_BUILD_SHARED=ON` builds DLLs instead of static libraries. A DLL exports that C
interface and nothing else - functions named `vgs_*`, with none of the C++ API,
the codec or the crypto reachable from outside. That is deliberate: the C++ API passes
`std::string` and `std::vector` across the boundary, which is fine for a static library
both sides compiled the same way, and a source of silent corruption across a DLL.

Choose between them on integration, not on secrecy. Neither hides the format: both carry
the whole decoder in machine code, and a static `.lib` is in fact the more talkative of
the two, since it keeps every internal symbol name for the linker to read. Take the static
library when the consumer builds with your compiler and runtime; take the DLL when they do
not, and have them use the C interface.

## Using it

Encoding automatically processes up to eight chunks concurrently (limited by hardware
threads and an 8 GiB estimated chunk working-set budget). This covers both compression
passes, spatial ordering, verification and bounds calculation. Output remains ordered;
the format, quality and compressed payloads are unchanged. Source preparation, callbacks
and file writes remain on the calling thread, so the editor's modifiers and decoder do
not need concurrent access. A large chunk can reduce effective concurrency; one oversized
chunk runs alone. This budget is not a hard limit on total application RAM.

Use `vgsencode --threads 1` for serial encoding, `--threads 8` for an explicit limit,
and `--chunk-memory-mib 8192` to change the estimated budget. The library exposes
`setChunkThreads()` / `setChunkMemoryBudget()` and equivalent C setters. The editor
uses the automatic defaults. MINT/PLY export has a separate writer and is unchanged.

Writing a capture is a handful of setters and a call:

```cpp
#include "vgsencoder/vgsencoder.h"

vgsenc::Encoder encoder;
encoder.setInputFile("boxing.mint");
encoder.setCoding(vgsenc::Coding::Compressed);   // or Uncompressed: still a .vgs
encoder.setSphericalHarmonicDegree(2);
encoder.setAuthor("SMN|The4DSCanner");
encoder.setCaptureStudio("Valladolid");
encoder.setProgressCallback([](int percent, const char *stage) {
  printf("%3d%% %s\n", percent, stage);
  return true;                                   // false cancels
});
if (!encoder.write("boxing.vgs"))
  fprintf(stderr, "%s\n", encoder.lastError().c_str());
printf("identifier: %s\n", encoder.uuidText().c_str());
```

There is a setter for every metadata field except the identifier, which is derived from
the metadata and the contents when the file is written, so two exports of the same take
agree and two different takes never collide.

Reading one is an open and a seek:

```cpp
#include "vgsdecoder/vgsdecoder.h"

vgsdec::Capture capture = vgsdec::Capture::openFile("boxing.vgs");
// If this line runs, the capture authenticated.

for (double t = 0; t < capture.duration(); t += 1.0 / 30) {
  const vgsdec::Frame &frame = capture.setTime(t);
  draw(frame.positions, frame.rotations, frame.scales, frame.colors, frame.splatCount);
}
```

`setTime` evaluates every splat on the CPU. `setOutput(Output::Packed)` stops after
decompressing instead, handing over the chunk's buffers and where the frame falls between
two of its samples, for a renderer that evaluates in its own shader: the per-frame cost
then stops depending on the splat count. `prepare` spreads a chunk's decompression over
the frames before it is needed, and `setThreadCount` or `setParallelFor` spread it over
cores. `vgsplay` measures all of it.

Anything wrong with a capture's authenticity - altered header, metadata, tables or chunk
directories, a broken or missing signature, an unknown key - throws
`vgsdec::Error("invalid 4dgs capture")`. That string is the same in every implementation,
including the JavaScript one, on purpose.

## The tools

| | |
|---|---|
| `vgsencode in.mint out.vgs [options]` | writes a capture; `--uncompressed` for pages without entropy coding, `--sh 0..3`, and a flag per metadata field |
| `vgsinfo capture.vgs` | prints what the capture says about itself |
| `vgsplay capture.vgs` | walks the whole timeline and reports what decoding it cost |
| `vgsdump capture.vgs 1.5 frame.ply` | one instant as a Gaussian splat `.ply` |
| `vgsexport capture.vgs out/` | the whole capture as a numbered `.ply` sequence |
| `vgspagecost capture.vgs` | where the bytes and decoding time go, per attribute and per detail level, and what a CPU-sorting player spends |

The default export is VGS 5: FSE, Pcodec and Raw selected independently per
attribute, with 65536 target rows per page and temporal SH splitting disabled.
The encoder measures actual sizes over the complete capture and selects a fast
mixture under a global 1% growth bound against rANS, including page alignment.
Decode-work estimates use the portable WASM profile; they are a heuristic rather
than a measurement of the viewer's device. rANS remains available where needed
to meet the size budget. No extra quantization is introduced.
The `.mint` import defaults to SH3; `--sh 0..3` selects a lower degree.
VGS 5 readers reject older VGS versions, including 4. Existing captures must be
exported again; changing their header version cannot convert them.

The encoder stores each group's splats in spatial (Morton) order inside their rank runs,
which makes captures about 2% smaller at no measurable decode cost; `--no-spatial-order`,
`setSpatialOrder(false)` or `vgs_encoder_set_spatial_order(e, 0)` keeps the source order.

Two experimental opt-in encoder settings preserve decoded attributes within VGS 5:
`--entropy-search` compares additional legal entropy/bit-split choices;
`--split-temporal-sh` divides the temporal SH dictionary into complete sample blocks
near `--page-rows`. The first trades encoding time for size, the second trades a little
size for smaller decode tasks. Both are off by default. The C++ setters are
`setEntropySearch(bool)` and `setTemporalShPageSplit(bool)`; the C interface exposes
`vgs_encoder_set_entropy_search` and `vgs_encoder_set_temporal_sh_page_split`.
See [the measurements and reproduction commands](experiments/entropy/README.md).
Neither option is recommended as a general decode-speed improvement: entropy search
saved less than 0.1% in the tested exports, while SH splitting left overall preparation
time essentially unchanged and increased the observed WASM heap in one capture.
See the [four-capture review and compatibility checks](docs/DECODER_EXPECTATIONS_REVIEW.md).

`vgsexport` is the bridge to everything that does not read VGS - the 3DGS tools, the DCC
importers, the training code all read per-frame `.ply`. Expect it to be large: a capture is
a few hundred megabytes precisely because it does not store frames independently.

Run `ctest --test-dir build_win64 -C Release` for the test suite.

## Decoding less: `Detail`

`prepare(chunk, budget, Detail)` says how much of a chunk to decode: `Positions`, `Base` or
`Full`, each holding everything the one before it does. `Positions` is for a renderer that
evaluates on the GPU but sorts on the CPU - WebGL, with no compute shaders to sort with -
and so needs positions every frame and nothing else; `positionsAt` asks for it on its own.
On `boxing_despill.vgs` it decodes a chunk in about a third of the time the base layer
takes, and the decoded chunk holds 10 MB rather than 25. `vgspagecost` measures it on any
capture, and prints what a CPU-sorting player then spends per second of playback.

The earlier `prepare(chunk, budget, bool)` still compiles and means what it did (true is
`Full`, false `Base`), and so does the JavaScript `{ sphericalHarmonics }` option.

## Research notes

The [VGS 5 implementation report](docs/VGS5_IMPLEMENTATION_20261023.md) records
the production hybrid policies, compatibility break, validation and final web
footprint, including the ScanMeNow PlayCanvas integration.

The [4DS/webplayer review](docs/REVISION_4DS_WEBPLAYER_20261023.md) separates
existing VGS mechanisms and earlier experiments from possible extensions. Its
concrete finding concerns read-ahead when a capture exceeds the cache budget;
it establishes no new compression improvement.

The [FSE/rANS comparison on boxingfull](docs/FSE_RANS_COMPARISON_20261023.md)
measures page sizes, native/WASM decoding and mixtures per attribute. It includes
matched entropy controls and keeps the production format and codecs unchanged.

The [portable mobile codec study](docs/MOBILE_CODEC_COMPARISON_20261023.md)
compares PivCo, FastPFOR and Pcodec against those baselines in scalar/SIMD128
WASM32, with a global 1% size budget and a standalone phone benchmark. Its
timings come from desktop Edge; physical Android/iPhone validation is pending.
The [rANS mixture follow-up](docs/RANS_MIX_COMPARISON_20261023.md) checks whether
retaining rANS improves those policies under global 1% and 0% size-growth caps.

## Third-party code

TweetNaCl remains vendored unchanged in the public domain. FSE (BSD-2-Clause)
and Pcodec/pco 1.0.4 (Apache-2.0), with their locked Rust dependencies, are vendored
under `core/third_party`. Distributed packages include `THIRD_PARTY_NOTICES.txt`.
FSE's U16 bitfields have a small documented MSVC layout fix.

Building VGS now requires Cargo/Rust 1.87+ and CMake 3.20+. Web builds additionally
need `rustup target add wasm32-unknown-unknown`. Registry sources are vendored;
the build uses `--offline --locked`. Native cross builds can set `VGS_RUST_TARGET`.
Consumers of the installed native SDK use prebuilt libraries and need no Rust.
The web downloads only the final decoder module, not Cargo or Rust libraries.
`VGS_WASM_SIMD128=ON` enables portable SIMD128 in Pcodec; turn it OFF for a scalar
module. AVX2 is not required. Release metadata stripping and Debug symbols work
as described in `decoder/wasm/README.md`.
