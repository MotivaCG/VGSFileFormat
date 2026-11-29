-- Dump every point channel of a 3ds Max 2027.3 Gaussian Splat to JSON so
-- analyze_probe.py can compare it with the synthetic PLY it was loaded from.
--
-- Interactive: select a Gaussian Splat (or Editable_Point) and run this file;
--   with nothing selected it loads vgs_probe.ply from this folder itself.
-- Batch:
--   3dsmaxbatch.exe probe_dump.ms -mxsString ply:"D:\...\vgs_probe.ply" -mxsString out:"D:\...\vgs_probe.max.json"
--
-- The dump is taken through an EditPointMod added to a copy of the object, so
-- a selected scene object is left untouched.

(
    local vgsT0 = timestamp()

    fn vgsJsonStr s =
    (
        s = substituteString (s as string) "\\" "\\\\"
        s = substituteString s "\"" "\\\""
        s = substituteString s "\n" "\\n"
        "\"" + s + "\""
    )

    fn vgsNum v = formattedPrint (v as float) format:".9g"

    fn vgsVal v =
    (
        local c = classOf v
        case c of
        (
            Float: vgsNum v
            Double: vgsNum v
            Integer: v as string
            Integer64: v as string
            BooleanClass: (if v then "true" else "false")
            UndefinedClass: "null"
            Point2: "[" + vgsNum v.x + "," + vgsNum v.y + "]"
            Point3: "[" + vgsNum v.x + "," + vgsNum v.y + "," + vgsNum v.z + "]"
            Point4: "[" + vgsNum v.x + "," + vgsNum v.y + "," + vgsNum v.z + "," + vgsNum v.w + "]"
            Quat: "[" + vgsNum v.x + "," + vgsNum v.y + "," + vgsNum v.z + "," + vgsNum v.w + "]"
            Color: "[" + vgsNum v.r + "," + vgsNum v.g + "," + vgsNum v.b + "," + vgsNum v.a + "]"
            default: vgsJsonStr ((c as string) + ":" + (v as string))
        )
    )

    fn vgsArgs =
    (
        local plyPath = undefined
        local outPath = undefined
        try (plyPath = maxOps.mxsCmdLineArgs[#ply] as string) catch (plyPath = undefined)
        try (outPath = maxOps.mxsCmdLineArgs[#out] as string) catch (outPath = undefined)
        if plyPath == "undefined" do plyPath = undefined
        if outPath == "undefined" do outPath = undefined
        local here = getFilenamePath (getThisScriptFilename())
        if plyPath == undefined do plyPath = here + "vgs_probe.ply"
        if outPath == undefined do outPath = (getFilenamePath plyPath) + (getFilenameFile plyPath) + ".max.json"
        #(plyPath, outPath)
    )

    fn vgsCountPoints node =
    (
        local m = EditPointMod()
        addModifier node m
        classOf node -- force the stack to evaluate
        local n = 0
        local ok = false
        try (ok = m.EditPoint.GetPointCount node &n) catch ()
        deleteModifier node m
        format "VGS probe: % points via EditPointMod (ok %, % ms)\n" n ok (timestamp() - vgsT0)
        if ok == true then n else -1
    )

    -- Returns #(node, howLoaded) or #(undefined, reason).
    fn vgsLoadPly plyPath =
    (
        if not doesFileExist plyPath do return #(undefined, "missing file " + plyPath)
        local msg = ""

        -- 1. Native GaussianSplat object pointing at the file.
        local node = undefined
        try
        (
            node = GaussianSplat()
            node.baseObject.sourceFile = plyPath
            classOf node
            format "VGS probe: GaussianSplat created (% ms)\n" (timestamp() - vgsT0)
            local n = vgsCountPoints node
            if n > 0 do return #(node, "GaussianSplat.sourceFile")
            msg += "GaussianSplat.sourceFile gave 0 points; "
        )
        catch (msg += "GaussianSplat.sourceFile failed: " + (getCurrentException()) + "; ")
        if node != undefined and isValidNode node do delete node

        -- 2. Regular importer.
        local before = for o in objects collect o
        try (importFile plyPath #noPrompt) catch (msg += "importFile failed: " + (getCurrentException()) + "; ")
        local fresh = for o in objects where findItem before o == 0 collect o
        for o in fresh do
        (
            if vgsCountPoints o > 0 do return #(o, "importFile -> " + ((classOf o.baseObject) as string))
        )
        #(undefined, msg + "importFile gave " + (fresh.count as string) + " node(s) without points")
    )

    local args = vgsArgs()
    local plyPath = args[1]
    local outPath = args[2]

    local src = undefined
    local how = ""
    local temporary = false
    if selection.count == 1 then
    (
        src = selection[1]
        how = "selection"
    )
    else
    (
        local r = vgsLoadPly plyPath
        src = r[1]
        how = r[2]
        temporary = true
    )
    if src == undefined do
    (
        format "VGS probe: could not get a point object (%)\n" how
        throw ("VGS probe: " + how)
    )

    local node = copy src
    local m = EditPointMod()
    addModifier node m
    classOf node -- force the stack to evaluate
    local api = m.EditPoint

    local count = 0
    if not (api.GetPointCount node &count) do
    (
        delete node
        throw "VGS probe: EditPoint.GetPointCount failed"
    )
    local ids = #()
    api.GetAllIds node &ids
    local positions = #()
    local posOk = api.GetPositions ids node &positions
    local names = #()
    api.GetAllChannelNames node &names
    local stdEnums = #()
    try (api.GetStandardChannelEnums node &stdEnums) catch ()

    local f = createFile outPath
    format "{\n" to:f
    format "\"loadedBy\": %,\n" (vgsJsonStr how) to:f
    format "\"plyPath\": %,\n" (vgsJsonStr plyPath) to:f
    format "\"maxVersion\": %,\n" (vgsJsonStr ((maxVersion()) as string)) to:f
    format "\"sourceClass\": %,\n" (vgsJsonStr ((classOf src.baseObject) as string)) to:f
    format "\"systemUnit\": %,\n" (vgsJsonStr ((units.SystemType) as string)) to:f
    format "\"systemScale\": %,\n" (vgsNum units.SystemScale) to:f
    format "\"nodeTransform\": %,\n" (vgsJsonStr (src.transform as string)) to:f

    format "\"properties\": {" to:f
    local first = true
    for p in (getPropNames src.baseObject) do
    (
        local v = undefined
        try (v = getProperty src.baseObject p) catch (v = "<error>")
        if not first do format "," to:f
        first = false
        format "\n  %: %" (vgsJsonStr (p as string)) (vgsJsonStr (v as string)) to:f
    )
    format "\n},\n" to:f

    format "\"standardChannelEnums\": [" to:f
    for i = 1 to stdEnums.count do format "%%" (if i > 1 then "," else "") (vgsJsonStr (stdEnums[i] as string)) to:f
    format "],\n" to:f

    format "\"count\": %,\n" count to:f
    format "\"ids\": [" to:f
    for i = 1 to ids.count do format "%%" (if i > 1 then "," else "") ids[i] to:f
    format "],\n" to:f
    format "\"positionsOk\": %,\n" (vgsVal posOk) to:f
    format "\"positions\": [" to:f
    for i = 1 to positions.count do format "%%" (if i > 1 then "," else "") (vgsVal positions[i]) to:f
    format "],\n" to:f

    format "\"channels\": [" to:f
    for ci = 1 to names.count do
    (
        local name = names[ci]
        local cid = -1
        local dtype = #F32
        local defv = undefined
        local vals = #()
        local idOk = api.GetChannelId name node &cid
        local propsOk = false
        local valsOk = false
        if idOk do
        (
            propsOk = api.GetChannelProps cid node &dtype &defv
            valsOk = api.GetChannelValues cid ids node &vals
        )
        if ci > 1 do format "," to:f
        format "\n {\"name\": %, \"id\": %, \"type\": %, \"default\": %, \"ok\": %,\n  \"values\": [" \
            (vgsJsonStr name) cid (vgsJsonStr (dtype as string)) (vgsVal defv) (vgsVal (idOk and propsOk and valsOk)) to:f
        for i = 1 to vals.count do format "%%" (if i > 1 then "," else "") (vgsVal vals[i]) to:f
        format "]}" to:f
    )
    format "\n]\n}\n" to:f
    close f

    delete node
    if temporary and isValidNode src do delete src
    format "VGS probe: % points, % channels -> %\n" count names.count outPath
)
