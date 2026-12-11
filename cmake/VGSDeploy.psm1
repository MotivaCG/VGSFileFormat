# Shared packaging steps for the three independently installed VGS applications.
$ErrorActionPreference = "Stop"

function Assert-VGSInstallerTools([string]$Configuration, [string]$Iscc) {
    if ($Configuration -ieq "debug") {
        throw "Installers require a Release build. Use -SkipInstaller to deploy Debug files only."
    }
    if (-not (Test-Path -LiteralPath $Iscc -PathType Leaf)) {
        throw "Inno Setup 6 not found: $Iscc"
    }
}

function Copy-VGSCompilerRuntime([string]$DeployDir) {
    $destination = Join-Path $DeployDir "vc_redist.x64.exe"
    if (Test-Path -LiteralPath $destination -PathType Leaf) { return }

    # windeployqt normally copies this when Qt Creator supplies the MSVC environment.
    # Also support a normal PowerShell session, where those variables are absent.
    $candidates = @()
    if ($env:VCToolsRedistDir) {
        $candidates += Join-Path $env:VCToolsRedistDir "vc_redist.x64.exe"
    }
    if ($env:VCINSTALLDIR) {
        $candidates += Join-Path $env:VCINSTALLDIR "Redist\MSVC\v143\vc_redist.x64.exe"
    }
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path -LiteralPath $vswhere) {
        $installations = & $vswhere -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        foreach ($installation in $installations) {
            $candidates += Join-Path $installation "VC\Redist\MSVC\v143\vc_redist.x64.exe"
        }
    }
    foreach ($candidate in $candidates) {
        if (Test-Path -LiteralPath $candidate -PathType Leaf) {
            Copy-Item -LiteralPath $candidate -Destination $destination -Force
            return
        }
    }
    throw "vc_redist.x64.exe is missing. Run deploy from the MSVC environment or install the Visual C++ Redistributable component in Visual Studio."
}

function Invoke-VGSInstaller([string]$SourceDir, [string]$App, [string]$DeployDir, [string]$Iscc) {
    # Always package the directory this invocation just deployed, never an old source-tree copy.
    $installer = Join-Path $SourceDir "installer\${App}_InnoSetup.iss"
    & $Iscc /Qp "/DMyAppPathToInclude=$DeployDir" $installer
    if ($LASTEXITCODE -ne 0) { throw "The $App installer did not compile ($LASTEXITCODE)." }
}

Export-ModuleMember -Function Assert-VGSInstallerTools, Copy-VGSCompilerRuntime, Invoke-VGSInstaller
