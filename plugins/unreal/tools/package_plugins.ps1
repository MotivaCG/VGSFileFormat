# Precompiled packages of the Unreal plugins, one per engine version: what someone without a
# compiler unzips into <Project>/Plugins (or what Fab takes). For each engine it assembles VGS
# and PGS (CMake targets vgs_unreal_plugin, pgs_unreal_plugin), builds each with RunUAT
# BuildPlugin (Editor, Development and Shipping binaries; the .uplugin gets that EngineVersion),
# drops Intermediate, makes the plugin's editor assets with that engine's editor, zips it as
# <name>-unreal-<version>-UE<engine>-Win64.zip, and checks that the zip loads: a blank project
# with only that plugin is opened by UnrealEditor-Cmd and its classes and assets must be there,
# with nothing rebuilt.
#
# The assets (the actor's icon, the shadow light function material) are made for each engine
# by tools/create_actor_icons.py and create_shadow_light_function.py, replacing those in
# Content/: an asset saved by a newer engine does not load in an older one. That editor runs
# with rendering, so the plugin's shaders are compiled for the engine there as well, and a
# shader that does not compile fails the package.
#
#   .\package_plugins.ps1                         every engine under E:\UE_INSTALL (UE_5.8 and later)
#   .\package_plugins.ps1 -Engines 5.8,5.9        some of them
#   .\package_plugins.ps1 -Plugins PGS -SkipCheck
#
# CMake runs it when VGS_UNREAL_ENGINES lists engines (plugins/unreal/CMakeLists.txt), with
# -SkipAssemble because it has assembled the plugins itself, and -Config for its configuration.
#
# Packages go to <build>\plugins\unreal\<config>\packages\UE<engine>\. Building happens in a
# short folder (-WorkDir) because Unreal's intermediate paths pass Windows' 260 characters
# under a long one. Run it from any shell; RunUAT finds Visual Studio itself.

param(
    [string[]]$Engines = @(),
    [string[]]$Plugins = @("VGS", "PGS"),
    [string]$EngineRoot = "E:\UE_INSTALL",
    [string]$BuildDir = "",
    [string]$WorkDir = "D:\Temp\ubp",
    [string]$Config = "Release",
    [switch]$SkipAssemble,
    [switch]$SkipCheck
)

$ErrorActionPreference = "Stop"
# "5.8,5.9" arrives as one string through powershell -File: split lists on commas.
$Engines = @($Engines | ForEach-Object { $_ -split "," } | Where-Object { $_ })
$Plugins = @($Plugins | ForEach-Object { $_ -split "," } | Where-Object { $_ })
foreach ($p in $Plugins) { if ($p -notin @("VGS", "PGS")) { throw "Unknown plugin ${p}: VGS or PGS." } }
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
if (-not $BuildDir) { $BuildDir = Join-Path $repo "build_win64" }
$stage = Join-Path $BuildDir "plugins\unreal\$Config"
$out = Join-Path $stage "packages"

# Engines: UE_<major>.<minor> folders with RunUAT, 5.8 and later (the plugins' floor: their
# shaders call engine functions 5.6 and 5.7 do not have).
$available = Get-ChildItem $EngineRoot -Directory -Filter "UE_5.*" |
    Where-Object { Test-Path (Join-Path $_.FullName "Engine\Build\BatchFiles\RunUAT.bat") } |
    ForEach-Object { $_.Name.Substring(3) } |
    Where-Object { [version]$_ -ge [version]"5.8" } | Sort-Object { [version]$_ }
if ($Engines.Count -eq 0) { $Engines = $available }
foreach ($e in $Engines) { if ($available -notcontains $e) { throw "No UE $e with RunUAT under $EngineRoot." } }

if (-not $SkipAssemble) {
    foreach ($name in $Plugins) {
        Write-Host "Assembling $name"
        & cmake --build $BuildDir --config $Config --target "$($name.ToLower())_unreal_plugin"
        if ($LASTEXITCODE -ne 0) { throw "Assembling $name failed." }
    }
}

# A class each plugin must register once loaded: its runtime actor, and for PGS its importer.
$classes = @{
    VGS = @("/Script/VGSRuntime.VGSCaptureActor")
    PGS = @("/Script/PGSRuntime.PGSSplatActor", "/Script/PGSEditor.PGSSplatFactory")
}
# The editor assets each plugin carries, made for each engine by New-PluginAssets.
$assets = @{
    VGS = @("/VGS/Icons/S_VGSCapture", "/VGS/Materials/M_SplatShadowLightFunction")
    PGS = @("/PGS/Icons/S_PGSCapture", "/PGS/Materials/M_SplatShadowLightFunction")
}

# A Blueprint-only project at $Project holding just the plugin at $Package, for a commandlet.
function New-HostProject([string]$Project, [string]$Engine, [string]$Name, [string]$Package) {
    if (Test-Path $Project) { Remove-Item -Recurse -Force $Project }
    New-Item -ItemType Directory -Force (Join-Path $Project "Plugins") | Out-Null
    Copy-Item -Recurse $Package (Join-Path $Project "Plugins\$Name")
    @{ FileVersion = 3; EngineAssociation = $Engine; Category = ""; Description = "";
       Plugins = @(@{ Name = $Name; Enabled = $true }, @{ Name = "PythonScriptPlugin"; Enabled = $true },
                   @{ Name = "EditorScriptingUtilities"; Enabled = $true }) } |
        ConvertTo-Json -Depth 4 | Set-Content -Encoding utf8 (Join-Path $Project "Host.uproject")
}

# Runs a Python script in $Engine's editor on a host project and returns the log's lines
# matching "<Tag> ...". $Render compiles shaders (and the plugin's, which a fault there stops).
function Invoke-EditorScript([string]$Engine, [string]$Project, [string]$Script, [string]$Tag, [switch]$Render) {
    $editor = Join-Path $EngineRoot "UE_$Engine\Engine\Binaries\Win64\UnrealEditor-Cmd.exe"
    $log = Join-Path $Project "$Tag.log"
    $arguments = @("`"$(Join-Path $Project 'Host.uproject')`"", "-run=pythonscript", "-script=`"$Script`"",
                   "-unattended", "-nosplash", "-stdout", "-FullStdOutLogOutput")
    $arguments += if ($Render) { "-AllowCommandletRendering" } else { "-nullrhi" }
    $p = Start-Process -FilePath $editor -PassThru -NoNewWindow -RedirectStandardOutput $log -ArgumentList $arguments
    if (-not $p.WaitForExit(1800000)) { Stop-Process -Id $p.Id -Force; throw "UE $Engine ${Tag}: timed out; see $log" }
    $result = Select-String -Path $log -Pattern "$Tag (.*)" | Select-Object -Last 1
    if (-not $result -or $result.Matches[0].Groups[1].Value -ne "ok") {
        $fault = Select-String -Path $log -Pattern "error: |error X|Fatal error" | Select-Object -First 3 | ForEach-Object { $_.Line.Trim() }
        throw "UE $Engine ${Tag}: $(if ($result) { $result.Line } elseif ($fault) { $fault -join ' | ' } else { 'no result' }); see $log"
    }
}

# The plugin's editor assets, made by this engine's editor into the package's Content/.
function New-PluginAssets([string]$Engine, [string]$Name, [string]$Package) {
    $content = Join-Path $Package "Content"
    Get-ChildItem $content -Recurse -Filter *.uasset -ErrorAction SilentlyContinue | Remove-Item
    New-Item -ItemType Directory -Force $content | Out-Null
    $project = Join-Path $WorkDir "assets\UE$Engine-$Name"
    New-HostProject $project $Engine $Name $Package
    $tools = $PSScriptRoot
    $script = Join-Path $project "assets.py"
    @"
import os, runpy, unreal
os.environ['VGS_ASSET_PLUGINS'] = '$Name'
for script in (r'$tools\create_actor_icons.py', r'$tools\create_shadow_light_function.py'):
    runpy.run_path(script, run_name='__main__')
unreal.log('PACKAGEASSETS ok')
"@ | Set-Content -Encoding utf8 $script
    Invoke-EditorScript $Engine $project $script "PACKAGEASSETS" -Render
    Copy-Item -Recurse -Force (Join-Path $project "Plugins\$Name\Content\*") $content
    foreach ($asset in $assets[$Name]) {
        $file = Join-Path $Package ("Content" + $asset.Substring($Name.Length + 1) + ".uasset")
        if (-not (Test-Path $file)) { throw "UE $Engine ${Name}: $asset was not made." }
    }
}

function Test-Package([string]$Engine, [string]$Name, [string]$Package) {
    $project = Join-Path $WorkDir "check\UE$Engine-$Name"
    New-HostProject $project $Engine $Name $Package
    $script = Join-Path $project "check.py"
    $wanted = ($classes[$Name] | ForEach-Object { "'$_'" }) -join ", "
    $wantedAssets = ($assets[$Name] | ForEach-Object { "'$_'" }) -join ", "
    @"
import unreal
missing = [c for c in ($wanted,) if unreal.load_class(None, c) is None]
missing += [a for a in ($wantedAssets,) if unreal.load_asset(a) is None]
unreal.log('PACKAGECHECK ' + ('missing ' + ', '.join(missing) if missing else 'ok'))
"@ | Set-Content -Encoding utf8 $script
    Invoke-EditorScript $Engine $project $script "PACKAGECHECK"
    # Nothing may have been compiled: the binaries in the zip are the ones used.
    if (Test-Path (Join-Path $project "Plugins\$Name\Intermediate")) { throw "UE $Engine ${Name}: the plugin was rebuilt on load." }
}

$results = @()
foreach ($engine in $Engines) {
    $uat = Join-Path $EngineRoot "UE_$engine\Engine\Build\BatchFiles\RunUAT.bat"
    foreach ($name in $Plugins) {
        $source = Join-Path $stage "$name\$name.uplugin"
        $version = (Get-Content $source -Raw | ConvertFrom-Json).VersionName
        $package = Join-Path $WorkDir "UE$engine\$name"
        $log = Join-Path $WorkDir "UE$engine-$name.log"
        if (Test-Path $package) { Remove-Item -Recurse -Force $package }
        New-Item -ItemType Directory -Force (Split-Path $package) | Out-Null
        Write-Host "UE $engine ${name}: building (log $log)"
        & cmd /c "`"$uat`" BuildPlugin -Plugin=`"$source`" -Package=`"$package`" -TargetPlatforms=Win64 > `"$log`" 2>&1"
        if ($LASTEXITCODE -ne 0) {
            $results += [pscustomobject]@{ Engine = $engine; Plugin = $name; Result = "build failed: see $log" }
            continue
        }
        Remove-Item -Recurse -Force (Join-Path $package "Intermediate") -ErrorAction SilentlyContinue
        Write-Host "UE $engine ${name}: making its assets"
        try { New-PluginAssets $engine $name $package }
        catch { $results += [pscustomobject]@{ Engine = $engine; Plugin = $name; Result = "$_" }; continue }
        $check = "not checked"
        if (-not $SkipCheck) {
            try { Test-Package $engine $name $package; $check = "loads" }
            catch { $results += [pscustomobject]@{ Engine = $engine; Plugin = $name; Result = "$_" }; continue }
        }
        # The zip holds the plugin folder itself, debug symbols left out (they triple its size).
        $dest = Join-Path $out "UE$engine"
        New-Item -ItemType Directory -Force $dest | Out-Null
        $zip = Join-Path $dest "$($name.ToLower())-unreal-$version-UE$engine-Win64.zip"
        $tmp = Join-Path $WorkDir "zip\$name"
        if (Test-Path $tmp) { Remove-Item -Recurse -Force $tmp }
        New-Item -ItemType Directory -Force (Split-Path $tmp) | Out-Null
        robocopy $package $tmp /E /XF *.pdb /NFL /NDL /NJH /NJS /NP | Out-Null
        if ($LASTEXITCODE -ge 8) { throw "Copying $package failed." }
        if (Test-Path $zip) { Remove-Item $zip }
        # tar (bsdtar, in Windows since 1803): Compress-Archive of PowerShell 5 writes "\" in
        # entry names, which other unzippers (and Fab) take as part of the file name.
        # Named by path: Git's GNU tar, first in PATH under Git Bash, takes "D:" for a host.
        & (Join-Path $env:SystemRoot "System32\tar.exe") -a -c -f $zip -C (Split-Path $tmp) $name
        if ($LASTEXITCODE -ne 0) { throw "Zipping $name failed." }
        $results += [pscustomobject]@{ Engine = $engine; Plugin = $name; Result = "$check, $([math]::Round((Get-Item $zip).Length / 1MB, 1)) MB: $zip" }
    }
}
$results | Format-Table -AutoSize -Wrap
if ($results | Where-Object { $_.Result -notmatch "^(loads|not checked)" }) { exit 1 }
