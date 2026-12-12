# VGSSplatRenderer: a copy of Epic's Gaussian Splat renderer

**This is Epic's code, copied from Unreal Engine 5.9.0 final (CL 61469031; until 2026-12-10, the preview, CL 60351404) and changed in a few
places. When the plugin moves to another engine version, the copy has to be taken again
from that version and the changes applied again.** The steps are at the end.

What is copied:

| from Epic's `Engine/Plugins/GaussianSplat` | to `plugins/unreal/VGS` |
|---|---|
| `Source/GaussianSplatSceneViewExtension/` (the renderer module) | `Source/VGSSplatRenderer/` |
| the 14 shaders it compiles, `Shaders/Private/GaussianSplat*.usf/.ush` and `Shaders/Public/SphericalGaussianCommon.ush` (not Niagara's) | `Shaders/Private/SplatRenderer/` |
| the shared headers, `Shaders/Shared/GaussianSplatShared.h` and `GaussianSplatDefinitions.h` (read by C++ and HLSL) | `Shaders/Shared/` |
| from the GaussianSplat runtime module, `GaussianSplatCommon.h` (the coordinate space enum) and `GaussianSplatCluster.h` | `Source/VGSSplatRenderer/Internal/` |
| the data of the LUT assets `/GaussianSplat/LUTs/UE_InverseFilmicTC` and `_Full` | `Resources/InverseToneCurve/` (by hand, see *The LUTs*) |

The PGS plugin uses the same copy: `tools/assemble_pgs.cmake` copies it from
here and renames it again (`VGSSplat` to `PGSSplat`, `/Plugin/VGS/` to
`/Plugin/PGS/`), so a change made here reaches both.

Every copied file starts with a line saying so. Everything VGS changed is marked
`VGS CHANGE` in the code, and the whole set of changes is
[`tools/vgs_renderer_changes.patch`](tools/vgs_renderer_changes.patch).

## Why a copy

Epic's renderer blends splats in **linear light**: each splat's colour is made linear before
blending (`CalculateColor` in `GaussianSplatShading.usf`). Captures are trained blending in
**sRGB values**, as almost all 3D Gaussian splatting training does, and the VGS viewer draws
them that way. The difference hardly shows on opaque surfaces but is large for faint
splats: a 20 % splat over black gives about 48 % of its colour in linear instead of 20 %. On
`maria_simbo_carrito.vgs` that is a purple haze through and around dark hair, and a
coloured fringe on edges, which the viewer does not show. It was confirmed on 2026-11-10 by
rendering the same frame on the CPU both ways (same kernel and clamp as the viewer) before
touching Unreal: only the linear blend showed it.

The blend is inside Epic's renderer, so there was no way to change it from outside: the
plugin already handed Epic its own splat buffers through `RegisterExternalProxySource`, and
all of that still works the same. The choices were a renderer of our own or a copy of
Epic's with the blend changed. The copy was chosen for being small to change, at the price
of keeping it in step with the engine.

The copied files keep Epic's copyright line and are under the Unreal Engine EULA, not under
any VGS licence. Check what the EULA allows before shipping the plugin's source to people
who are not Unreal Engine licensees.

## What was renamed, and what was not

Epic's plugin may be enabled beside the copy (for its own splat assets), so everything that
would collide was renamed by [`tools/copy_epic_splat_renderer.py`](tools/copy_epic_splat_renderer.py):

- the module, `GaussianSplatSceneViewExtension` to `VGSSplatRenderer`, and its API macro;
- every class, struct, namespace and file named `GaussianSplat*` to `VGSSplat*`
  (`FVGSSplatRenderProxy`, `FVGSSplatViewExtension`, `UVGSSplatSubsystem`,
  `VGSSplat::RegisterExternalProxySource`, ...);
- global shader types, whose names must be unique in the process, including the three
  that do not say GaussianSplat (`FCullClustersCS`, `FInverseToneCurvePostBlendPS`,
  `FHardwareRasterizeStochasticDepthPS` become `FVGSSplat...`);
- shader paths, `/Plugin/GaussianSplat/Private/` to `/Plugin/VGS/Private/SplatRenderer/`
  (mapped by the `VGSShaders` module);
- console variables, `r.GaussianSplat.*` to `r.VGSSplat.*`, so the copy has its own
  (`r.VGSSplat.Depth`, `r.VGSSplat.Falloff`, ...), separate from Epic's;
- stats, the CSV category, the GPU stat, the log category (`LogVGSSplat`);
- the shared headers and the two runtime headers the renderer used (`FVGSSplatShared`,
  `FVGSSplatCluster`, `EVGSSplatCoordinateSpace`, under `/Plugin/VGS/Shared/` and in the
  copy's `Internal/`).

Nothing of Epic's plugin is used any more, so the plugins need no GaussianSplat plugin, and
build against engines that have none (before 5.9). The script leaves alone the few names of
Epic's runtime module the copied code mentions (`UGaussianSplatComponent`,
`FGaussianSplatRenderResource`, `GaussianSplat::IsEnabled`, the LUT asset paths), and the
VGS changes remove that code.

Not copied: `GaussianSplatSceneViewExtensionRenderer.h/.cpp`, which register Epic's
components with the renderer. Epic's splat assets are drawn by Epic's renderer and never by
this copy.

## What was changed

All marked `VGS CHANGE`; `tools/vgs_renderer_changes.patch` is the exact diff.

1. **Shading** (`VGSSplatShading.usf`, `CalculateColor`). With `BlendInSRGB` (new parameter,
   from the proxy), the colour stays the sRGB value, clamped to [0, 1] as the viewer clamps
   it, instead of Epic's sRGB to linear to working colour space. With it off, Epic's code,
   unchanged.
2. **Rasterization** (`VGSSplatHardwareRasterize.usf`, `VGSSplatTileRasterize.usf`). No
   `View.PreExposure` when writing splat colour: the target is the scratch texture, and
   exposure is applied after the colour is made linear.
3. **Composite** (`VGSSplatInverseToneCurvePostBlend.usf`, Epic's post-blend pass). With
   `BlendInSRGB`: unpremultiply the scratch to the splat layer's sRGB colour, make it linear,
   then as Epic: the inverse tone curve if asked for, the working colour space; then the new
   `Intensity`, pre-exposure, and premultiply again. Without it, Epic's composite, with
   `Intensity` and with pre-exposure applied here rather than in rasterization. In both, an
   optional grade (`Grade`: gamma, contrast about 0.5, saturation; then `Tint` multiplies)
   on the unpremultiplied sRGB values before they are made linear, faded out below 5 %
   opacity; skipped entirely when both are (1, 1, 1).
4. **Pipeline** (`VGSSplatRenderPipeline.cpp`). Splats always go through the scratch texture
   when the platform supports it (Epic uses it only for the inverse tone curve, expected
   depth or downsampling), since the composite is what makes the blend linear. New shader
   parameters `BlendInSRGB` (shading, composite), `Intensity`, `Grade`, `Tint` and `GradeActive`
   (composite).
5. **Proxy** (`VGSSplatRenderPipeline.h`, `FVGSSplatRenderProxy`). New `Intensity` (a scale
   on the linear colour; VGS's *Intensity (EV)* is 2^EV), `bBlendInSRGB`, `Grade` and `Tint`;
   for lit captures `bLit`, `SelfIllumination`, `Roughness`, `Specular`, `NormalSmoothing`
   and `NormalBuffer`.
6. **Module** (`VGSSplatRendererModule.cpp`). No registration with Epic's
   `FGaussianSplatRendererRegistry`.
7. **Lit captures** (*Lighting* Shaded). The view extension also overrides
   `PostRenderBasePassDeferred_RenderThread` and draws there, into the GBuffer, the proxies
   with `bLit` (when `VGSSplat::SupportsLit`: deferred, hardware rasterization);
   the post-process pass draws the rest, so each proxy is drawn in one pass only.
   `VGSSplat::RenderLit` sorts front to back and forces the expected-depth path; the shading
   pass (`VGSSplatShading.usf`, `VGSShadedNormal`) writes each splat's view-space normal,
   from the proxy's `NormalBuffer` (the capture's normals) or its shortest axis turned to the
   camera; the vertex and pixel shaders (`VGS_LIT` permutation of
   `VGSSplatHardwareRasterize.usf`) accumulate it, opacity-weighted, beside the depth
   moments; and a new full-screen pass, `FVGSSplatGBufferPS` in `VGSSplatGBuffer.usf`, writes
   SceneColor (emissive), GBuffer A-C through Unreal's `EncodeGBuffer` and depth, after a
   bilateral filter of the normal over the proxy's `NormalSmoothing`. With Substrate's own
   material buffer it writes instead the buffer's first three slices and its top layer, one
   simple slab packed with `PackSubstrateOut` (`SUBSTRATE_FASTPATH`: without it a global
   shader packs the complex encoding, and those tiles go unlit in a scene with no complex
   material), with the buffer's UAV from `View.SubstrateViewData.SceneData`, as the engine's
   `DebugProbes.usf`. Console variables `r.VGSSplat.Lit.Dither`, `r.VGSSplat.Lit.MinCoverage`
   and `r.VGSSplat.Lit.NormalSmoothing`. The grade
   moved into `VGSSplatGrade.ush`, shared by the composite and the GBuffer pass.
   `VGSSplatGrade.ush` and `VGSSplatGBuffer.usf` are VGS's own files in the copy's folder:
   copying again removes them, and the patch adds them back.
8. **Build rules** (`VGSSplatRenderer.Build.cs`). `bTreatAsEngineModule`, since a project
   plugin needs it to see the renderer's `Internal/` headers; a dependency on `VGSShaders`,
   which maps `/Plugin/VGS`; no GaussianSplat or GaussianSplatShader; `Shaders/Shared` on the
   include path; the plugin's name (`VGSSPLAT_PLUGIN_NAME`, from its `.uplugin`) and
   `Resources/InverseToneCurve` as a runtime dependency, for the LUTs.
9. **No Epic plugin** (`VGSSplatViewExtension.cpp/.h`, the deleted `VGSSplatTransform.h`).
   The code that registered and updated Epic's `UGaussianSplatComponent`s is removed (only
   external sources are drawn); `GaussianSplat::IsEnabled` (`r.GaussianSplat`) became the
   copy's own `r.VGSSplat`.
10. **The LUTs** (`VGSSplatInverseToneCurveLUT.cpp`, `...LUTCache.h`). Built on the render
    thread, on first use, from `Resources/InverseToneCurve/*.vgslut` (65 x 65 x 65 RGBA16F
    textures), instead of loading Epic's `UVolumeTexture` assets, which only 5.9 has and
    older engines cannot load. The same on every engine version. Compared on 2026-11-10 with
    the assets themselves: the same image (mean difference 0.33 of 255, TSR noise).
11. **Engine versions** (`VGSSplatRenderPipeline.cpp`, `VGSSPLAT_ENGINE_5_9`). Before 5.9
    there is no `SortGPUBuffersIndirect` and no `VET_UInt2`: the GPU-driven pipeline and
    vertex attribute fetch are off there (the classic path, and Win64 does not need vertex
    attribute fetch). Built against 5.8 and 5.9 on 2026-11-11. For 5.6 and 5.7 (2026-11-18):
    `UE_LOG` where Epic's 5.9 code has `UE_LOGF`; `Containers/SortedSet.h` (unused) left out;
    `GetGPUSortPassCount`, which Engine exports only from 5.8, counted in the copy before it;
    and in `VGSSplatShadowLightFunction.cpp`, `CastShadows && CastDynamicShadows` for
    `CastsDynamicShadow()` (5.8+) and, on 5.6, the render command that
    `SetLightFunctionMaterial_GameThread` (5.7+) runs. All four engines are built and
    load-checked by `tools/package_plugins.ps1`.
12. **Normals without a side** (`FVGSSplatRenderProxy::bNormalsFaceCamera`; `HasNormals` 2 in
    `VGSSplatShading.usf`): a proxy's normals may be directions only (PGS's shortest
    axes), turned towards the camera as the shortest axis is.
13. **Dithering off by default** (`r.VGSSplat.Lit.Dither` 0): TSR left it speckled.
14. **Shadow casters** (VGS's own files in the copy's folders:
    `Internal/VGSSplatShadowVertexFactory.h`, `Private/VGSSplatShadowVertexFactory.cpp`,
    `Shaders/Private/SplatRenderer/VGSSplatShadowVertexFactory.ush`). A vertex factory that
    draws a splat buffer into Unreal's shadow depth passes, an octahedron per splat at a
    random opacity cutoff, for primitives whose scene proxy adds its meshes (the capture's and
    PGS's), with `r.VGSSplat.Shadow.Method` 2, or 1 for every light but the main
    directional one (whose shadow views it recognises by their direction). In the renderer
    module because vertex
    factory types have to be registered before shaders are compiled (PostConfigInit). Its
    parameters can change every frame (updated in place).
15. **Sources prepared before shadows** (`VGSSplatViewExtension.h/.cpp`):
    `FOnPrepareVGSSplatSources`, broadcast from `PreRenderViewFamily_RenderThread`, and a
    `RegisterExternalProxySource` that takes it besides the collect delegate. A capture
    uploads or evaluates its instant there, before shadow depth passes, so that its shadows
    cast the frame on screen; Epic's sources are collected only inside the view's pass.
16. **Depth-resolved splat shadows** (`VGSSplatLightShadow.*`,
    `VGSSplatShadowLightFunction.cpp`, `VGSSplatDeepShadow.ush`): a 64-bin optical-depth
    grid built before lighting, shared by the family's views. A Light Function samples
    cumulative transmittance at the receiver depth and UE combines it with native visibility.
    The light component's saved material is kept; existing user functions use native casters.
    VGS and PGS share one MID with independent slots. The shipped material assets are
    rebuilt by `tools/create_shadow_light_function.py`; keep them when refreshing the copy.
    Development automation tests rasterize the faint-front/strong-back regression on the GPU.
17. **Project settings** (`Private/VGSSplatSettings.h/.cpp`, a `UDeveloperSettings`; the
    `DeveloperSettings` module in the build rules): the shadow method, self-shadowing and the
    map's texel size, softness and bias, under Project Settings > Plugins > the plugin's
    name, written to the `r.VGSSplat.Shadow.*` console variables.
18. **Whole lit normals** (2026-11-12, after an outside review). A lit splat's view-space
    normal is packed octahedral over the whole sphere (`VGSSplatPackOctNormal` in
    `VGSSplatCommon.ush`) instead of its x and y as halves. The raster pass writes its z,
    weighted as the moments, into a third target (`VGSSplat.NormalZ`, RGBA16F, the same UNDER
    blend; `RasterizeHardware`'s `OutNormalZ`). `VGSSplatGBuffer.usf` normalises the weighted
    sum of x, y and z. Before, it rebuilt z as `-sqrt(1 - x² - y²)`, which lost z's sign and
    pulled every average towards the camera.
    The normal smoothing counts neighbours by depth, or by the local plane, and by default
    also by how alike their normal is (`r.VGSSplat.Lit.NormalSmoothing.Mode` 0 to 3, default
    2; `.Tolerance` 0.015 of the distance, `.Bias` 0.5 cm). Measured on andreavictor, mode 2
    smooths flat parts as the old filter did (0.51 against 0.50 degrees of residual noise)
    and changes folds and an arm over the torso half as much (8.4 against 15.3 degrees). The
    plane modes were noisier (1.1 to 1.6).
19. **Receiver depth and velocity** (2026-11-17): lit rasterization keeps the nearest
    splat reaching 50% per-pixel opacity, with expected depth as fallback. Oriented normals
    keep their side. The normal-Z target's free channels carry opacity-weighted object motion;
    the GBuffer pass combines it with camera motion and writes encoded scene velocity at the
    surviving depth. GPU playback keeps a previous buffer only for Shaded captures, with
    correspondence inside a chunk; CPU playback and chunk changes supply actor motion only.
    `VGSSplatMotionDebug.*` supplies optional development readback before TSR, gated by
    `r.VGSSplat.Debug.MotionReadback` and absent in Shipping builds.
20. **Clusters from the capture** (2026-12-10, with 5.9 final, where clusters are
    mandatory and quantized positions are relative to each cluster's box). A source fills the
    proxy's cluster buffer itself: VGS from the file's clusters (`cluster_boxes` and
    `cluster_ids`, see FORMAT.md), boxes measured on the GPU each frame around the live
    splats; CPU playback and files without them, runs of 256 records. Quantized shadow
    casters (`VGSSplatClusterBoxes.ush`, the proxy's `ClusterBoxBuffer`) find a splat's
    cluster by binary search in a typed buffer of two `uint4` per cluster.
21. **Tile rendering for several captures** (`r.VGSSplat.TileRendering`: 0 off, 1 always,
    2, the default, when a view draws more than one dataset). Epic's tiles sort every
    proxy's splats together; Epic turns them off for the inverse tone curve and keeps one
    colour treatment per view. Here each splat carries its own proxy's: the shading pass
    (`VGSTileColor` in `VGSSplatShading.usf`) grades, linearises, applies the proxy's
    inverse tone curve LUT, intensity and working colour space per splat, and writes the
    shared target encoded (`TileColorMode` 1, sign-preserving sRGB, `VGSEncodeColor` in
    `VGSSplatGrade.ush`) when any proxy blends in sRGB, or linear (2) otherwise; the
    composite decodes (`BlendInSRGB` 2) and applies pre-exposure.
22. **One renderer for VGS and PGS** (`Internal/SplatRendererShare.h`, a modular feature
    `ISplatRendererShare`, ABI-checked). Each plugin's copy registers; in a view where more
    than one draws, the last by name (VGS) leads: it collects the others' proxies and draws
    them all in one sort, and the others skip their unlit pass.
23. **5.9 final rename** (`copy_epic_splat_renderer.py`): `GAUSSIANSPLAT_API` (the log
    category, now in Epic's runtime module) becomes the renderer's export macro;
    `LogVGSSplat` is defined in `VGSSplatRendererModule.cpp`.
24. **Deep shadow inset** (2026-12-12): the own shadow map now applies the component's
    `ShadowInset`, as native shadow casters do. Its vertex shader uses the stored outward
    normal (or the shortest axis oriented away from the bounds centre), transforms it with
    the inverse transpose, and moves the caster inward in world centimetres before
    rasterization. Previously this setting affected only native shadow maps; faint VGS
    splats could still shadow their own receiver surface in blotches. The GPU depth test
    checks that inset moves the nearest caster while retaining faint front occlusion.
    The proxy carries the inset, so the shared renderer ABI is now 2.
25. **Normal confidence preserves visibility** (2026-12-12). The lit raster's three
    targets keep the same transmittance. Back-facing normals contribute nothing to the normal
    numerator, through `VGSSplatSurfaceMoments.ush`, while depth and motion retain the
    colour's visibility weights. Reducing the moments' alpha as well exposed deeper layers:
    many faint back surfaces could reverse the visible skin's normal and produce changing
    dark patches even without shadows. `Lighting.SurfaceMomentVisibility` draws the real
    moment writer through hardware UNDER blending: a faint front surface and 64 low-confidence
    back layers must keep colour transmittance, exactly the front normal, and normalized
    depth and motion. Confidence fades continuously at grazing angles, using the ray through
    the actual pixel rather than the splat centre. The raster pixel shader's reciprocal-W
    `SV_Position.w` must be replaced with 1 when reconstructing NDC with
    `SvPositionToScreenPosition`. The arm comparison at 11 source frames, including a chunk
    transition, kept base colour identical; playback also checks the contact region.
26. **Motion at faint edges** (2026-12-12): `VGSSplatGBuffer.usf` shares velocity evaluation
    between its surface pass and `EdgeVelocityPS`. The latter writes only velocity, testing
    against scene depth without changing it, where the capture's footprint is too faint to
    write an opaque surface. Motion blur runs after temporal reconstruction and otherwise
    reads the background velocity at those edge pixels, pulling background into hair and
    limbs. `r.VGSSplat.Lit.EdgeVelocity` defaults to 1 and allows an A/B check with 0.
27. **Born splats have no previous deformation** (2026-12-12): the default shading opacity
    threshold is zero. Testing previous opacity only with `< threshold` accepted the zero
    opacity and dummy origin of inactive records as history. Their first visible frame then
    received a large false motion vector, and motion blur opened green holes in hair and
    clothing. `VGSSplatMotion.ush` requires positive previous opacity as well as meeting the
    threshold; otherwise it uses the current local position, retaining only actor motion.
    `Lighting.MotionBirthVisibility` runs that production selection on the GPU at zero and
    positive thresholds, checking born records, existing records, and actor translation.

### The LUTs

Epic's two inverse tone curve LUTs are data, not code: their source mip was dumped from the
5.9 assets in an editor (a console command in the host project, since removed: load each
`UVolumeTexture` and write `Source.GetMipData(Data, 0)`), and packed by
`tools/pack_inverse_tone_curve_luts.py` (RGB half floats, zlib; alpha is 1 everywhere). If a
later engine changes the assets, dump and pack them again.

Outside the copy, in the VGS plugin's own code: `VGS.uplugin` lists `VGSSplatRenderer`
(Runtime, PostConfigInit, Win64); `VGSRuntime` registers its splat sources with
`VGSSplat::RegisterExternalProxySource` instead of Epic's; and the capture component has
*Blend Space* (sRGB, the default, or Linear, for a capture trained in linear light) and
*Gamma*, *Contrast*, *Saturation* and *Tint* (the proxy's `Grade` and `Tint`), *Lighting*,
*Self-illumination Amount*, *Roughness*, *Specular* and *Normal Smoothing*, and applies *Intensity (EV)*
through the proxy instead of in the splat data, where the per-splat
clamp would cut it.

One consequence to know: without scratch support (an RGBA16F render target that can be
blended; every desktop GPU has it) the colours would be composited as sRGB values taken as
linear, and pre-exposure would be missing. Win64 is the only platform the plugin builds for.

## Moving to another engine version

1. See what Epic changed: diff `Engine/Plugins/GaussianSplat/Source/GaussianSplatSceneViewExtension`
   and `Engine/Plugins/GaussianSplat/Shaders` between the old engine and the new one. Epic's
   plugin is experimental in 5.9; anything may move.
2. Copy again from the new engine. This replaces `Source/VGSSplatRenderer` and
   `Shaders/Private/SplatRenderer` whole:

   ```
   python plugins/unreal/tools/copy_epic_splat_renderer.py <new engine root>
   ```

   If it fails, or the result does not compile, the lists in the script are what to update:
   shaders added or removed (`SHADERS`), Epic types the copy should keep using (`KEEP`),
   and shader types whose names do not say GaussianSplat (`SHADER_TYPES`; two global shader
   types of one name stop the engine at start-up).
3. Apply the VGS changes (the patch also adds VGS's own files in the copy's folders and
   deletes `VGSSplatTransform.h`), from `plugins/unreal`:

   ```
   cd plugins/unreal
   patch -p1 < tools/vgs_renderer_changes.patch
   ```

   Rejected hunks are where Epic changed the same code; redo those changes by hand, from the
   list above and the `VGS CHANGE` comments in the patch. Then regenerate the patch against a
   fresh copy (copy into a scratch folder with the script's second argument, and
   `diff -ruN` the two), so it applies cleanly next time.
4. Update the engine version in this file, and check that `VGSRuntime` still compiles against
   the proxy (`FVGSSplatRenderProxy`) and `VGSSplat::RegisterExternalProxySource`.
5. Look at it: the same frame with *Blend Space* sRGB and Linear (Linear should look like
   Epic's own renderer), *Invert UE Tone Curve* on and off, *Intensity (EV)*, the grade
   (`set VGSCaptureComponent Saturation 0` in `-ExecCmds` sets it on every capture; a colour
   has commas, which `-ExecCmds` splits on, so put its `set` in a file under the engine's
   `Engine/Binaries` and run `exec <file>`). The host project
   has `/Game/Stress/Close` and `/Game/Stress/Close_Linear` for this, and
   `vgs.Debug.After 8 HighResShot 1920x1080` in `-ExecCmds` takes the screenshot once
   things have loaded. For lighting, `/Game/Stress/Lit` (a capture with normals, Shaded, a
   red point light on its left), `Lit_Self` (the same, self-illuminated) and `Lit_Axis`
   (no normals, Shaded); `ShowFlag.VisualizeBuffer 1,r.BufferVisualizationTarget
   WorldNormal` shows the normals it wrote. `/Game/Stress/Color_Neon`, `Color_Rim` and
   `Color_RGB` are the same capture in the dark under two or three coloured point lights.
   Substrate without changing the project: `-ini:Engine:[/Script/Engine.RendererSettings]:r.Substrate=1`
   on the command line (the first start compiles every shader again), and
   `r.Substrate.ViewMode 4` shows its tile classification: every tile the capture covers
   should be simple (green).

The copy was taken and checked this way on 2026-11-10, and the patch regenerated the same
way after the lighting changes: copying again and applying it reproduced the plugin's files
exactly.
