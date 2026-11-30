; VGS plugins installer (Inno Setup 6): the 3ds Max, Houdini and Unreal Engine plugins in
; one program, each one offered only for the applications it finds installed, and each one
; chosen or left out on the components page.
;
; Built by the top-level build (VGS_BUILD_INSTALLERS, target VGSPlugins_installer), which
; stages every plugin it built into one folder and passes, with /D:
;   Stage            the staged folder: 3dsmax\VGS, houdini\{vgs.json,vgs}, unreal\UE<v>\{VGS,PGS}
;   MyAppVersion     VGS Editor's version, which the plugins ship with
;   Parts            a generated include with the Unreal components and files, one set per
;                    engine the plugins were packaged for, and UnrealEngines ("5.6, 5.7") and
;                    UnrealFound (a Pascal expression: is any of them installed)
;   MaxYear, MaxRegistry          when the 3ds Max plugin was built (2027, 29.0)
;   HoudiniVersion                when the Houdini plugin was built (22.0)
;
; Where each application is, from the registry (64-bit view):
;   3ds Max <year>   HKLM\SOFTWARE\Autodesk\3dsMax\<year - 1998>.0, Installdir
;   Houdini <M.m>    HKLM\SOFTWARE\Side Effects Software\Houdini, a value per build, named
;                    after it (22.0.0.429) and holding its folder
;   Unreal <M.m>     HKLM\SOFTWARE\EpicGames\Unreal Engine\<M.m>, InstalledDirectory
; and where each plugin goes:
;   3ds Max          this user's %APPDATA%\Autodesk\ApplicationPlugins\VGS (as installed by
;                    hand; one copy per machine and another per user would load twice)
;   Houdini          this user's Documents\houdini<M.m>\packages (vgs.json and vgs\)
;   Unreal           <engine>\Engine\Plugins\Marketplace\VGS and \PGS, precompiled for it
; Unreal's engines usually live under Program Files, so the installer runs as administrator.

#ifndef Stage
  #error Build this installer with the top-level build: target VGSPlugins_installer.
#endif
#ifndef MyAppVersion
  #error MyAppVersion not given.
#endif
#ifndef Parts
  #error Parts not given.
#endif

#define MyAppName "VGS Plugins"
#define MyAppPublisher "VGS"
#define MyAppURL "https://www.the4dscanner.com"
#define MyAppOutputPath AddBackslash(SourcePath) + "..\..\installers"
#define MyAppVersionNum MyAppVersion + ".0"

[Setup]
; AppId identifies the VGS plugins for upgrades and uninstall; never reuse it.
AppId={{38805D70-E871-4F0C-9D4E-2BEC674D461A}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppVerName={#MyAppName} {#MyAppVersion}
VersionInfoVersion={#MyAppVersionNum}
VersionInfoProductVersion={#MyAppVersionNum}
VersionInfoCompany={#MyAppPublisher}
VersionInfoCopyright=Copyright (c) 2026 Victor M. Feliz. All rights reserved.
AppPublisher={#MyAppPublisher}
AppPublisherURL={#MyAppURL}
AppSupportURL={#MyAppURL}
AppCopyright=Copyright (c) 2026 Victor M. Feliz. All rights reserved.
; Only the uninstaller lives here: each plugin goes where its application looks.
DefaultDirName={autopf}\VGS Plugins
DisableDirPage=yes
DisableProgramGroupPage=yes
UninstallDisplayName={#MyAppName} {#MyAppVersion}
UninstallDisplayIcon={app}\logo.ico
SetupIconFile=..\..\logo.ico
PrivilegesRequired=admin
; /CURRENTUSER installs without administrator rights, for engines this user can write to.
PrivilegesRequiredOverridesAllowed=commandline
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir={#MyAppOutputPath}
OutputBaseFilename=VGSPluginsInstaller_v{#MyAppVersion}
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Messages]
SelectComponentsDesc=Which plugins should be installed?
SelectComponentsLabel2=These are the applications found on this computer that the plugins support. Tick the plugins to install and untick the rest. Close the applications first.

[Types]
Name: "found"; Description: "Every application found"
Name: "custom"; Description: "Choose"; Flags: iscustom

[Components]
#ifdef MaxYear
Name: "max"; Description: "3ds Max {#MaxYear}: VGS Capture"; Types: found custom; Check: HasMax
#endif
#ifdef HoudiniVersion
Name: "houdini"; Description: "Houdini {#HoudiniVersion}: VGS Capture"; Types: found custom; Check: HasHoudini
#endif

[Files]
Source: "..\..\logo.ico"; DestDir: "{app}"; Flags: ignoreversion
#ifdef MaxYear
Source: "{#Stage}\3dsmax\VGS\*"; DestDir: "{userappdata}\Autodesk\ApplicationPlugins\VGS"; Components: max; Flags: ignoreversion recursesubdirs createallsubdirs
#endif
#ifdef HoudiniVersion
Source: "{#Stage}\houdini\*"; DestDir: "{code:HoudiniPackages}"; Components: houdini; Flags: ignoreversion recursesubdirs createallsubdirs
#endif

[InstallDelete]
; A plugin is replaced whole, so nothing of an older version stays beside the new one.
#ifdef MaxYear
Type: filesandordirs; Name: "{userappdata}\Autodesk\ApplicationPlugins\VGS"; Components: max
#endif
#ifdef HoudiniVersion
Type: filesandordirs; Name: "{code:HoudiniPackages}\vgs"; Components: houdini
#endif

[UninstallDelete]
#ifdef MaxYear
Type: filesandordirs; Name: "{userappdata}\Autodesk\ApplicationPlugins\VGS"; Components: max
#endif
#ifdef HoudiniVersion
Type: filesandordirs; Name: "{code:HoudiniPackages}\vgs"; Components: houdini
#endif

; The Unreal components, files and deletions, one set per engine.
#include Parts

[Code]
const
  Key64 = HKLM64;

{ 3ds Max: its version's key with a folder that exists. }
function HasMax: Boolean;
var
  Dir: String;
begin
#ifdef MaxRegistry
  Result := RegQueryStringValue(Key64, 'SOFTWARE\Autodesk\3dsMax\{#MaxRegistry}', 'Installdir', Dir)
            and DirExists(Dir);
#else
  Result := False;
#endif
end;

{ Houdini: a build of this major.minor among the values of its key. }
function HoudiniFolder: String;
var
  Names: TArrayOfString;
  I: Integer;
  Dir: String;
begin
  Result := '';
#ifdef HoudiniVersion
  if RegGetValueNames(Key64, 'SOFTWARE\Side Effects Software\Houdini', Names) then
    for I := 0 to GetArrayLength(Names) - 1 do
      if (Pos('{#HoudiniVersion}.', Names[I]) = 1)
         and RegQueryStringValue(Key64, 'SOFTWARE\Side Effects Software\Houdini', Names[I], Dir)
         and DirExists(Dir) then
      begin
        Result := Dir;
        Exit;
      end;
#endif
end;

function HasHoudini: Boolean;
begin
  Result := HoudiniFolder <> '';
end;

{ The packages folder of this user's Houdini preferences. }
function HoudiniPackages(Param: String): String;
begin
#ifdef HoudiniVersion
  Result := ExpandConstant('{userdocs}\houdini{#HoudiniVersion}\packages');
#else
  Result := '';
#endif
end;

{ An Unreal Engine of this version: its folder, '' when it is not installed. }
function UnrealFolder(Version: String): String;
var
  Dir: String;
begin
  Result := '';
  if RegQueryStringValue(Key64, 'SOFTWARE\EpicGames\Unreal Engine\' + Version, 'InstalledDirectory', Dir)
     and DirExists(AddBackslash(Dir) + 'Engine\Plugins') then
    Result := RemoveBackslashUnlessRoot(Dir);
end;

function HasUnreal(Version: String): Boolean;
begin
  Result := UnrealFolder(Version) <> '';
end;

{ Where an engine's plugins from outside go. }
function UnrealPlugins(Version: String): String;
begin
  Result := UnrealFolder(Version) + '\Engine\Plugins\Marketplace';
end;

function AnythingFound: Boolean;
begin
  Result := HasMax or HasHoudini or {#UnrealFound};
end;

function InitializeSetup: Boolean;
begin
  Result := AnythingFound;
  if not Result then
    MsgBox('None of the applications these plugins are for was found on this computer:'#13#10
#ifdef MaxYear
      + #13#10'  3ds Max {#MaxYear}'
#endif
#ifdef HoudiniVersion
      + #13#10'  Houdini {#HoudiniVersion}'
#endif
#if UnrealEngines != ""
      + #13#10'  Unreal Engine {#UnrealEngines}'
#endif
      , mbInformation, MB_OK);
end;

{ The components page shows where each plugin will go. }
procedure CurPageChanged(CurPageID: Integer);
var
  I: Integer;
  Caption, Where: String;
begin
  if CurPageID <> wpSelectComponents then
    Exit;
  for I := 0 to WizardForm.ComponentsList.Items.Count - 1 do
  begin
    Caption := WizardForm.ComponentsList.ItemCaption[I];
    Where := '';
    if Pos('3ds Max', Caption) = 1 then
      Where := ExpandConstant('{userappdata}\Autodesk\ApplicationPlugins')
    else if Pos('Houdini', Caption) = 1 then
      Where := HoudiniPackages('')
    else if Pos('Unreal Engine ', Caption) = 1 then
      Where := UnrealPlugins(Copy(Caption, 15, Pos(':', Caption + ':') - 15));
    if (Where <> '') and (Pos(' (', Caption) = 0) then
      WizardForm.ComponentsList.ItemCaption[I] := Caption + '  (' + Where + ')';
  end;
end;
