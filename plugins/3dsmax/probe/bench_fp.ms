-- Per-frame write cost of a whole Gaussian Splat frame through Function Publishing.
-- Batch: 3dsmaxbatch.exe bench_fp.ms -mxsString ply:"D:\...\bench.ply" -listenerLog bench.log
-- Results are the BENCH lines of the listener log (see the plugin md, section 6bis).
(
    local T0 = timestamp()
    fn ms t = (timestamp() - t)
    fn memMB = ((sysInfo.getMAXMemoryInfo())[3] / 1048576.0)
    local plyPath = maxOps.mxsCmdLineArgs[#ply] as string

    local t = timestamp()
    local gs = GaussianSplat()
    gs.baseObject.sourceFile = plyPath
    classOf gs
    format "BENCH load %ms mem %MB\n" (ms t) (memMB())

    local m = EditPointMod()
    addModifier gs m
    t = timestamp(); classOf gs
    format "BENCH addModifier+eval %ms\n" (ms t)
    local api = m.EditPoint
    local ids = #()
    t = timestamp(); api.GetAllIds gs &ids
    format "BENCH GetAllIds % ids %ms\n" ids.count (ms t)
    local names = #()
    api.GetAllChannelNames gs &names

    -- Read every channel once (these arrays stand in for a decoded frame).
    local cids = #()
    local data = #()
    local readTotal = 0
    for nm in names where nm != "Autodesk 3dsmax Selection" do
    (
        local cid = 0
        api.GetChannelId nm gs &cid
        local vals = #()
        t = timestamp()
        api.GetChannelValues cid ids gs &vals
        readTotal += ms t
        append cids cid
        append data vals
    )
    format "BENCH read % channels %ms mem %MB\n" cids.count readTotal (memMB())

    -- Cost of building MAXScript arrays from scratch (what a decoder bridge must do).
    t = timestamp(); local fa = for i = 1 to ids.count collect (i * 0.001); format "BENCH build float array %ms\n" (ms t)
    t = timestamp(); local pa = for i = 1 to ids.count collect [i, 0, 0]; format "BENCH build point3 array %ms\n" (ms t)
    t = timestamp(); local qa = for i = 1 to ids.count collect (quat 0 0 0 1); format "BENCH build quat array %ms\n" (ms t)
    fa = pa = qa = undefined

    -- Write the whole frame three times through EditPointMod.
    with undo off
    (
        for round = 1 to 3 do
        (
            local tr = timestamp()
            local perType = #()
            for k = 1 to cids.count do
            (
                t = timestamp()
                api.SetChannelValues cids[k] ids data[k] gs
                local dt = ms t
                if round == 1 and (k <= 6 or k == cids.count) do format "BENCH   write % %ms\n" names[k] dt
            )
            local wt = ms tr
            t = timestamp(); classOf gs; local et = ms t
            format "BENCH EditPointMod round % write %ms eval %ms mem %MB\n" round wt et (memMB())
        )
    )

    -- Positions only through the typed point3 path.
    local pos = #()
    api.GetPositions ids gs &pos
    t = timestamp(); api.SetPositions ids pos gs; format "BENCH SetPositions (typed) %ms\n" (ms t)

    -- Same writes on an Editable_Point base object (PointObject interface, no modifier).
    local ep = GaussianSplat()
    ep.baseObject.sourceFile = plyPath
    classOf ep
    local conv = false
    try (convertTo ep Editable_Point; conv = true) catch (format "BENCH convertTo failed: %\n" (getCurrentException()))
    if conv do
    (
        local po = ep.baseObject.PointObject
        format "BENCH Editable_Point class % count %\n" (classOf ep.baseObject) (po.GetPointCount())
        local epIds = #()
        po.GetAllIds &epIds
        with undo off
        (
            for round = 1 to 2 do
            (
                local tr = timestamp()
                for k = 1 to cids.count do
                (
                    local cid = 0
                    po.GetChannelId names[k] &cid
                    po.SetChannelValues cid epIds data[k]
                )
                local wt = ms tr
                t = timestamp(); classOf ep; local et = ms t
                format "BENCH Editable_Point round % write %ms eval %ms mem %MB\n" round wt et (memMB())
            )
        )
        local p2 = #()
        po.GetPositions epIds &p2
        t = timestamp(); po.SetPositions epIds p2; format "BENCH EP SetPositions (typed) %ms\n" (ms t)
    )
    format "BENCH total %ms\n" (ms T0)
)
