-- Viewport check of the VGS 3ds Max plugin: needs the GUI, quits Max when done.
--   3dsmax.exe -silent -U MAXScript viewport_check.ms
-- Reads the capture and output folder from the environment (VGS_TEST_CAPTURE, VGS_TEST_OUT),
-- grabs the active viewport's buffer (not the screen) at a few frames and times playback.
(
    local logFile = undefined
    fn say s =
    (
        format "VIEWPORT %\n" s
        if logFile != undefined do (format "%\n" s to:logFile; flush logFile)
    )
    local capturePath = systemTools.getEnvVariable "VGS_TEST_CAPTURE"
    local outDir = systemTools.getEnvVariable "VGS_TEST_OUT"
    logFile = createFile (outDir + "\\viewport_check.txt")
    try
    (
        resetMaxFile #noPrompt
        viewport.setLayout #layout_1
        viewport.setType #view_persp_user
        local c = VGSCapture()
        c.file = capturePath
        c.viewportRendering = #plugin -- Plugin first; Native, Sparse and Box at the end
        say ("modes by name: " + c.viewportRendering as string + " " + c.loop as string)
        say ("describe: " + (substituteString (VGSTools.describe c) "\r\n" " | "))
        sliderTime = 10f
        classOf c
        -- The same framing as batch_smoke.ms's render, through a camera, shaded.
        local centre = (c.min + c.max) / 2
        local size = length (c.max - c.min)
        local cam = Targetcamera pos:(centre + [0, -1.3 * size, 0.15 * size]) target:(Targetobject pos:centre)
        viewport.setCamera cam
        viewport.SetRenderLevel #smoothhighlights
        say ("bounds " + c.min as string + " " + c.max as string + ", render level " + (viewport.GetRenderLevel()) as string)
        completeRedraw()
        for f in #(10, 40) do
        (
            sliderTime = f
            completeRedraw()
            local dib = gw.getViewportDib()
            dib.filename = outDir + "\\viewport_" + f as string + ".png"
            save dib
            close dib
            say ("saved frame " + f as string + ": " + (VGSTools.frameAt c (f as time)))
        )
        -- Depth: a teapot in front of the left boxer, one behind the right one.
        local front = Teapot radius:8 pos:(centre + [-12, -30, -5]) wirecolor:yellow
        local back = Teapot radius:14 pos:(centre + [25, 45, 5]) wirecolor:green
        sliderTime = 10
        completeRedraw()
        local dibDepth = gw.getViewportDib()
        dibDepth.filename = outDir + "\\viewport_depth.png"
        save dibDepth
        close dibDepth
        delete #(front, back)
        -- Scrubbing frame by frame, as fast as it goes (each frame decoded exactly).
        local t0 = timestamp()
        for f = 0 to 60 do (sliderTime = f; completeRedraw())
        say ("61 frames scrubbed in " + (timestamp() - t0) as string + " ms")
        c.harmonics = false
        local t1 = timestamp()
        for f = 0 to 60 do (sliderTime = f; completeRedraw())
        say ("without harmonics: 61 frames in " + (timestamp() - t1) as string + " ms")
        -- Plugin without harmonics, to compare with Native (which shows them off here).
        sliderTime = 10
        completeRedraw()
        local dibPlain = gw.getViewportDib()
        dibPlain.filename = outDir + "\\viewport_plugin_nosh.png"
        save dibPlain
        close dibPlain
        -- The same under the other colour management modes (Plugin inverts whichever is on).
        local cmMode = ColorPipelineMgr.Mode
        for m in #(#Gamma, #Unmanaged) do
        (
            try
            (
                ColorPipelineMgr.Mode = m
                completeRedraw()
                local dibMode = gw.getViewportDib()
                dibMode.filename = outDir + "\\viewport_plugin_nosh_" + (m as string) + ".png"
                save dibMode
                close dibMode
                say ("colour management " + (ColorPipelineMgr.Mode as string) + " saved")
            )
            catch (say ("colour management " + (m as string) + " failed: " + getCurrentException()))
        )
        ColorPipelineMgr.Mode = cmMode
        completeRedraw()
        -- Viewport Rendering: Native (Max's own splats) and Box.
        c.viewportRendering = #native
        sliderTime = 10
        completeRedraw()
        local dibNative = gw.getViewportDib()
        dibNative.filename = outDir + "\\viewport_native.png"
        save dibNative
        close dibNative
        say ("native at frame 10: evaluates to " + (classOf c) as string + ", stats " + VGSTools.renderStats c)
        local t2 = timestamp()
        for f = 0 to 30 do (sliderTime = f; completeRedraw())
        say ("native without harmonics: 31 frames in " + (timestamp() - t2) as string + " ms, stats " + VGSTools.renderStats c + ", frame 30: " + (VGSTools.frameAt c 30f))
        c.viewportRendering = #sparse
        sliderTime = 10
        completeRedraw()
        local dibSparse = gw.getViewportDib()
        dibSparse.filename = outDir + "\\viewport_sparse.png"
        save dibSparse
        close dibSparse
        local t4 = timestamp()
        for f = 0 to 60 do (sliderTime = f; completeRedraw())
        say ("sparse: 61 frames in " + (timestamp() - t4) as string + " ms, frame 20: " + (VGSTools.frameAt c 20f))
        c.viewportRendering = #box
        sliderTime = 10
        completeRedraw()
        local dibBox = gw.getViewportDib()
        dibBox.filename = outDir + "\\viewport_box.png"
        save dibBox
        close dibBox
        local t3 = timestamp()
        for f = 0 to 60 do (sliderTime = f; completeRedraw())
        say ("box: 61 frames in " + (timestamp() - t3) as string + " ms, " + (VGSTools.frameAt c 20f))
        c.viewportRendering = #plugin
    )
    catch (say ("failed: " + getCurrentException()))
    say "done"
    if logFile != undefined do close logFile
    quitMax #noPrompt
)
