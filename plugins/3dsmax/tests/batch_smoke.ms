-- Headless smoke test of the VGS 3ds Max plugin, for 3dsmaxbatch:
--   3dsmaxbatch.exe batch_smoke.ms -mxsString capture:"D:\...\take.vgs" -mxsString out:"D:\...\outdir"
--       [-mxsString render:false]
-- Loads a capture in a VGS Capture object, evaluates it at a few frames, builds the native
-- splats a render would get (with and without harmonics), then renders one frame with Arnold
-- (watermarked without a licence). Prints SMOKE lines; the render goes to <out>\vgs_smoke.png.
(
    fn say s = format "SMOKE %\n" s
    local capturePath = maxOps.mxsCmdLineArgs[#capture] as string
    local outDir = maxOps.mxsCmdLineArgs[#out] as string
    local doRender = true
    try (doRender = (maxOps.mxsCmdLineArgs[#render] as string) != "false") catch ()

    resetMaxFile #noPrompt
    say ("class " + (VGSCapture as string) + ", system unit " + (units.SystemType as string))
    local c = VGSCapture()
    c.file = capturePath
    -- Plugin mode, so that c.min / c.max are the capture's own bounds (an Editable_Point's
    -- box is at least 10 system units wide). Renders always use the native splats.
    c.viewportRendering = #plugin
    say ("describe: " + (substituteString (VGSTools.describe c) "\r\n" " | "))
    for f in #(0, 1, 2, 10, 30, 31) do
    (
        local t0 = timestamp()
        local shown = VGSTools.frameAt c (f as time)
        say ("frame " + f as string + ": " + shown + " (" + (timestamp() - t0) as string + " ms)")
    )
    say ("bounds " + c.min as string + " " + c.max as string)
    say ("animation range " + animationRange as string + " fps " + frameRate as string)

    -- Saved and loaded back: the file name and settings travel with the scene.
    c.speed = 0.5
    local scene = outDir + "\vgs_smoke.max"
    saveMaxFile scene quiet:true
    resetMaxFile #noPrompt
    loadMaxFile scene quiet:true
    c = (for o in objects where classOf o.baseObject == VGSCapture collect o)[1]
    say ("reloaded: speed " + c.speed as string + ", frame 10: " + (VGSTools.frameAt c 10f))

    local ms = VGSTools.nativeTest c 10f false
    say ("native without harmonics: " + ms as string + " ms " + (VGSTools.lastError()))
    ms = VGSTools.nativeTest c 10f true
    say ("native with harmonics: " + ms as string + " ms " + (VGSTools.lastError()))

    if doRender do
    (
        try
        (
            renderers.current = Arnold()
            renderers.current.abort_on_license_fail = false
        )
        catch (say ("Arnold: " + getCurrentException()))
        local centre = (c.min + c.max) / 2
        local size = length (c.max - c.min)
        local cam = Targetcamera pos:(centre + [0, -1.3 * size, 0.15 * size]) target:(Targetobject pos:centre)
        local file = outDir + "\\vgs_smoke.png"
        local t0 = timestamp()
        try
        (
            local bmp = render camera:cam frame:10 outputwidth:360 outputheight:480 outputfile:file vfb:false
            local lit = 0
            for y = 0 to 479 by 4 do (for px in (getPixels bmp [0, y] 360) where (px.r + px.g + px.b) > 30 do lit += 1)
            say ("render " + (timestamp() - t0) as string + " ms, lit samples " + lit as string + " -> " + file)
            say ("render stats (renders, native builds, error): " + (VGSTools.renderStats c))
        )
        catch (say ("render failed: " + getCurrentException()))
    )
    say "done"
)
