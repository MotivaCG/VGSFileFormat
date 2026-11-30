# The 3ds Max plugin — working notes

A 3ds Max 2027 plugin: a **VGS Capture** object that plays `.vgs` captures on the scene's
timeline. The same player as the other integrations (`plugins/vgsbridge`, compiled in with
`VGSBRIDGE_STATIC`) decodes ahead of the playhead; what is particular to Max is how the
frames are drawn and rendered:

- **Viewport**: the Viewport rollout's Mode picks who draws it. **VGS Plugin** (the default): a
  splat renderer of its own, a Nitrous custom render item (`src/SplatRenderItem.cpp`,
  effect in `src/SplatShader.h`), about 30 fps, looking as Native does without its
  speckle. **Native**: the object evaluates to an Editable_Point of the instant, Max's own
  Gaussian splats (without the Points object's icon), rebuilt every frame (about 8 fps
  without harmonics on a 200k-splat capture); what the viewport shows is what Arnold
  renders. **Sparse**: Native with one splat in a hundred, about 60 fps, to see where and
  how it moves. **Box**: only the capture's bounding box, nothing decoded.
- **Render**: between Max's pre- and post-render notifications the object evaluates to an
  Editable_Point holding the instant as Max's own Gaussian splats (`src/NativePoints.cpp`),
  always with every splat, its harmonics as the Rendering rollout's Harmonics says
  (below) and, when the capture has them, its normals
  (the `InstanceNormal` channel); Arnold and V-Ray render it. The Rendering rollout's
  Splats picks how: **Filtered**, the default, filters them for the render camera
  (`src/RenderFilter.cpp`), since ray tracers draw them as stored, without the
  rasterizer's 0.3-pixel low-pass filter and anti-aliasing opacity compensation the
  capture was trained with, and thin splats come out as streaks; **Original** hands them
  over as stored: sharper, with those streaks. **Intensity (EV)** (same rollout) scales the light the splats give off, in the viewport and in renders: each +1 doubles
  it. **Invert View Transform**, on by default, puts the inverse of the frame buffer's
  display and view transform (ACES by default) into the render's splat colours
  (`src/SplatColour.cpp`), so that renders show the capture as captured, as the viewport
  does; off, its tone curve darkens the mid-tones. That needs 3ds Max 2027.3 with the
  Advanced Modeling package (the Points system); without it the viewport still works and
  renders show nothing.

Proprietary and free of charge, including for commercial use, under
[LICENSE.md](LICENSE.md); the package carries the decoder's licence as `DECODER-LICENSE.md`.
The research behind the design, in Spanish, is
[3dsmax_2027_3_gaussian_splatting_api.md](3dsmax_2027_3_gaussian_splatting_api.md).

## Layout

```
CMakeLists.txt        finds the SDK, builds vgs.dlo and the application package
package/              PackageContents.xml for %APPDATA% or ProgramData ApplicationPlugins
src/
  plugin.*            DLL entry points, string resources, class IDs
  VGSCapture.*        the object: evaluation, render switch, bounds, picking, rollout commands
  CaptureParams.*     its parameter block, class descriptor, rollouts, VGSCaptureModes interface
  CapturePlayer.*     the player and its frames in object space (axes, units, covariances)
  SplatRenderItem.*   the viewport renderer: sort, colour (SH), upload, two passes
  SplatShader.h       the HLSL effect (EWA projection, Gaussian falloff, depth pass)
  BoxRenderItem.*     the bounding box drawn in Box mode
  NativePoints.*      a frame as an Editable_Point through Function Publishing
  RenderFilter.*      the rasterizer's screen-space filter baked into the splats for a render camera
  SplatColour.*       exposure, and the inverse of the frame buffer's view transform for renders
  InfoPanel.*         the logo of the VGS Info rollout (logo.png, drawn with GDI+)
  VGSImport.cpp       File > Import for .vgs / .pgs
  VGSTools.cpp        VGSTools, a MAXScript interface for scripts and tests
  vgs.rc, resource.h  rollouts and strings
probe/                tools that measured Max's native splat conventions and costs
tests/                batch_smoke.ms (3dsmaxbatch), viewport_check.ms (GUI)
```

## Building and installing

Built with the rest when CMake finds a 3ds Max SDK: `VGS_3DSMAX_SDK` (the `maxsdk`
folder), or the newest `C:/Program Files/Autodesk/3ds Max <year> SDK/maxsdk`.

```
cmake --build build_win64 --config Release --target vgs_3dsmax_package
```

gives `build_win64/plugins/3dsmax/Release/VGS/` and `vgs-3dsmax-<version>-max2027.zip`.
Install by copying `VGS/` into `%APPDATA%\Autodesk\ApplicationPlugins\` (this user) or
`C:\ProgramData\Autodesk\ApplicationPlugins\` (everyone) and restarting Max. Uninstall by
deleting the folder.

Max reads `PackageContents.xml` and only loads components whose `Components Description`
is `"plugins parts"`; with any other description the package "loads" and the module does
not, silently.

## Using it

- **File > Import** a `.vgs` (or `.pgs`): one VGS Capture per file, and the scene's frame
  rate and range fitted to it. Or **Create > Geometry > VGS > VGS Capture**, click to
  place, then **Open Capture...**.
- **Capture** rollout: Open Capture (another file at any time), Reload, Fit Scene, Phase
  (the point of the capture shown at frame 0), Speed, Loop (From Capture / No Loop / Loop /
  Ping-Pong). Looping is the Houdini plugin's.
- **Rendering** rollout: Intensity (EV), in the viewport and in renders; Splats (Filtered /
  Original), Harmonics (From Camera / Per Ray / Off) and Invert View Transform, in renders
  (above and below). Each control has a tooltip.
- **Viewport** rollout: Mode (VGS Plugin / Native / Sparse / Box, above), Harmonics
  and Off While Playing. Every splat is drawn at its own size (Sparse aside).
- **VGS Info** rollout, last: the logo and what the capture says about itself (title,
  author and studio, project and take, copyright, duration and frames, splats and SH
  degree, how it plays, its size in metres, the file and its size).
- Axes and units are fixed: captures are written Y up in metres and come out Z up in the
  scene's system units.
- `VGS_SLOTS`, `VGS_THREADS`, `VGS_PLAYBACK_WAIT_MS`: as in the other integrations.

MAXScript: the class is `VGSCapture`; its parameters are `file`, `phase`,
`speed`, `harmonics`, `harmonicsOffWhilePlaying`, `intensityEV`, `invertViewTransform`, and,
by name (the mixin interface `VGSCaptureModes`), `viewportMode` (`#plugin`,
`#native`, `#sparse`, `#box`), `loop` (`#fromCapture`, `#noLoop`, `#loop`,
`#pingPong`), `renderSplats` (`#filtered`, `#original`) and `renderHarmonics`
(`#fromCamera`, `#perRay`, `#off`); the parameter block holds those four as
`viewportModeIndex`, `loopIndex`, `renderSplatsIndex` and `renderHarmonicsIndex`. Parameter IDs are
saved with scenes and never reused (`src/CaptureParams.h`).
In Native and Sparse, `classOf node` is `Editable_Point` (the evaluated object): find
captures with `classOf node.baseObject`. `VGSTools` (see `src/VGSTools.cpp`) has `describe`, `frameAt`, `nativeTest`, `renderStats` and
`snapshot`, which makes an Editable_Point node of one instant, for Max's own splat tools.

## How it was tested (2026-11-28, 3ds Max 2027.3, boxingfull.vgs: ~200k splats, SH 2)

`tests/batch_smoke.ms` under `3dsmaxbatch` (about 30 s):

```
3dsmaxbatch.exe tests\batch_smoke.ms -mxsString capture:"D:\...\boxingfull.vgs" -mxsString out:"D:\...\out"
```

- the class registers, frames decode (8-21 ms per evaluation after the first), bounds are
  upright and in inches, Fit Scene sets 30 fps and 0-100;
- save and reload keep the file and the settings (speed 0.5 shows 0.1667 s at frame 10);
- native splats of one frame: about 50 ms without harmonics, 235 ms with them;
- Arnold renders the frame from the VGS Capture node (watermarked without a licence: set
  `renderers.current.abort_on_license_fail = false`, or batch renders abort).

`tests/viewport_check.ms` opens Max's GUI for about a minute (it reads the viewport's
buffer, not the screen, and quits Max itself):

```
$env:VGS_TEST_CAPTURE = "D:\...\boxingfull.vgs"; $env:VGS_TEST_OUT = "D:\...\out"
& "C:\Program Files\Autodesk\3ds Max 2027\3dsmax.exe" -silent -U MAXScript tests\viewport_check.ms
```

- the capture draws correctly through a camera, the home grid behind it;
- teapots in front hide it and behind are hidden by it;
- scrubbing 61 frames, each decoded exactly, with a 1624x783 viewport: 2.0 s with
  harmonics, 1.8 s without (about 30 fps);
- Native: an Editable_Point rebuilt each frame, 31 frames in 3.6-3.9 s without harmonics
  (about 8 fps); Sparse (about 2k splats): 61 frames in 1.0 s; Box: 61 frames in 0.3-0.5 s;
- VGS Plugin looks the same under each colour management mode (OCIO, Gamma, Unmanaged) and
  as Native does: blue shirt 64,99,176 against 65,101,178, white belt 247,235,242 in both,
  RMS 0.03 over the silhouette.

`ctest -R keyleak_3dsmax` checks the module for the signing key, as for the other builds.

## Known behaviour

- VGS Plugin draws with the gizmos (its render item is in that visibility group). There
  Nitrous writes values straight to the screen whatever Max's colour management (measured:
  0.5 grey shows as 127 under OCIO, Gamma and Unmanaged), so the capture's sRGB colours
  are drawn and blended as they are, in display space, as it was trained, and as Max's
  native splats show them. The gizmos are drawn after the scene and the home grid, still
  tested against the scene's depth. In the shaded group, where it first drew, the viewport
  holds scene-linear values shown through its view transform (ACES by default): the
  capture came out washed out, and see-through where the grid, drawn after it, crossed it.
  Blending in display space there is not possible from a custom render item: Nitrous
  ignores `SetTarget` inside one, `TargetHandle::CopyFrom` of the viewport's target does
  not see the item's own draws (they run after Display returns), and an
  `ImmediateFragment` run from Display never draws its callback.
- Being a gizmo, the capture also shows in wireframe; picking uses a sample of the splat
  centres, and the bounding box when nothing is loaded.
- While a render runs, the viewport shows Max's native splats (the same evaluation feeds
  both); it goes back when the render ends.
- Harmonics at render (Rendering rollout, Harmonics). **From Camera**, the default:
  evaluated per splat along its direction from the render camera, as the rasterizer does,
  and handed over as the splat's colour only; exact for the camera, with the view
  transform's inverse applied exactly, but reflections and refractions see the camera's
  colours. **Per Ray**: handed over as `GS-f_rest_<k>` channels, in the PLY importer's
  order, for the renderer to evaluate along every ray; the inverse is applied to them to
  first order, and building takes longer (24 more channels: about 235 ms against 50 ms for
  200k splats). **Off**: the base colour only. From Camera falls back to Per Ray without
  a perspective render camera. Native and Sparse viewports and `VGSTools.snapshot` write
  the channels.
- The channels are turned from capture axes to object axes (`captureToObjectSh`, a fixed
  block-diagonal rotation per SH band, fitted once). Max's PLY importer leaves them in the
  file's axes, and Arnold evaluates them in object axes, node rotation included: left
  unturned, view-dependent colour comes out wrong (seen 2026-11-30 on
  andreavictor_normals.pgs: blue hair, washed-out eyes, with the node rotated or not, with
  normals or without). Turned, Arnold matches From Camera. V-Ray's axes are not verified.
- Colours at render are 0.5 + C0 * DC without clamping above 1; the PLY importer clamps.
- The render camera and resolution come from the render's parameters when it starts (the
  active viewport when it has no camera); renderers read the scene before their per-frame
  notification, which only updates the view when it carries a projection (Arnold's does
  not).
- V-Ray blends splats in sRGB, as captures are trained, only with its Gaussian splat setting
  for sRGB-trained splats on (the default in 3ds Max); otherwise it blends in linear, which
  washes colours out.
- V-Ray widens splats on screen itself (its Gaussian splat filtering) on top of the baked
  filter, so its renders come out slightly softer than the viewport. Baking only the opacity
  for it removes the double widening but makes V-Ray renders tens of times slower (6 s to
  130-450 s on boxingfull.vgs), so it is not done.
- Renders go through the frame buffer's view transform (ACES by default), which the
  viewport's splats skip: without Invert View Transform, whites come out at about 80 % and
  the mid-tones darker. The inverse is taken from Max's colour management when the render
  starts (`IColorPipelineMgr::GetDefaultViewingPipeline` for the frame buffer, inverted,
  then to linear sRGB), tabulated on a 33³ grid, and applied to each splat's colour; the
  harmonics follow to first order. The renderers blend splats before decoding them, so it
  is exact where one colour dominates a pixel and approximate where different colours mix.
  Near white the inverse grows steeply (16.3 for ACES at display white; 0.30 at mid grey
  against sRGB's 0.21); it is capped at 4 in linear so that thin white splats blended with
  dark ones do not glow. Unmanaged colour management, or a view that only encodes sRGB,
  leaves nothing to invert. Measured in Arnold on boxingfull.vgs (2026-11-30, inside the
  silhouette, against the viewport): RMS 25.4 without, 14.6 with, the median 77 and 108
  against the viewport's 98. Arnold seems to clip splat colours at 1, so its whites stay
  at about 80 % (207 against 249 at the 99th percentile); V-Ray clips only below 0.

## What is left

- Interactive testing by a user: rollouts, File > Import, real-time playback with the
  playbar (only scrubbing was timed), several captures.
- The packed GPU path (`vgsb_open_packed`, as Unreal) would take evaluation off the CPU.
- `.pgs` stills open through the same player; not tested here.
- An icon, localisation, a help page.
