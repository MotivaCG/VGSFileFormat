; VGS plugins installer (Inno Setup 6): the 3ds Max, Houdini and Unreal Engine plugins in
; one program, each one chosen or left out on the components page. Every plugin is offered;
; those for the applications found installed start ticked. An Unreal Engine that was not
; found asks for its folder on a page of its own when ticked; 3ds Max and Houdini need no
; folder, their plugins going to this user's preferences.
;
; Built by the top-level build (VGS_BUILD_INSTALLERS, target VGSPlugins_installer), which
; stages every plugin it built into one folder and passes, with /D:
;   Stage            the staged folder: 3dsmax\VGS, houdini\{vgs.json,vgs}, unreal\UE<v>\{VGS,PGS}
;   MyAppVersion     VGS Editor's version, which the plugins ship with
;   Parts            a generated include with the Unreal components and files, one set per
;                    engine the plugins were packaged for, and UnrealEngines ("5.8, 5.9")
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
;   Unreal           <engine>\Engine\Plugins\Marketplace\VGS and \PGS, precompiled for it,
;                    the engine's folder being the registry's or, when it has none, the one
;                    the user gives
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
; What is found decides what starts ticked, not an earlier installation.
UsePreviousSetupType=no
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
SelectComponentsLabel2=Tick the plugins to install. Those for the applications found on this computer are ticked already. An Unreal Engine that was not found asks for its folder on the next page. Close the applications first.

[Types]
Name: "custom"; Description: "Choose"; Flags: iscustom

[Components]
#ifdef MaxYear
Name: "max"; Description: "3ds Max {#MaxYear}: VGS Capture"
#endif
#ifdef HoudiniVersion
Name: "houdini"; Description: "Houdini {#HoudiniVersion}: VGS Capture"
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

var
  { The engines the plugins were packaged for and, for each one not installed, the page that
    asks for its folder (nil for an installed one). }
  Engines: TArrayOfString;
  EnginePages: array of TInputDirWizardPage;

{ An installed Unreal Engine of this version: its folder from the registry, '' if none. }
function InstalledUnreal(Version: String): String;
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
  Result := InstalledUnreal(Version) <> '';
end;

function EngineIndex(Version: String): Integer;
var
  I: Integer;
begin
  Result := -1;
  for I := 0 to GetArrayLength(Engines) - 1 do
    if Engines[I] = Version then
      Result := I;
end;

{ An engine's folder: the registry's, or the one given on its page. }
function UnrealFolder(Version: String): String;
var
  I: Integer;
begin
  Result := InstalledUnreal(Version);
  if Result <> '' then
    Exit;
  I := EngineIndex(Version);
  if (I >= 0) and (EnginePages[I] <> nil) then
    Result := RemoveBackslashUnlessRoot(EnginePages[I].Values[0]);
end;

{ Where an engine's plugins from outside go. }
function UnrealPlugins(Version: String): String;
begin
  Result := UnrealFolder(Version) + '\Engine\Plugins\Marketplace';
end;

{ An engine's components: its VGS and PGS plugins. }
function UnrealComponents(Version: String): String;
var
  Id: String;
begin
  Id := 'ue' + Version;
  StringChangeEx(Id, '.', '', True);
  Result := Id + '\vgs,' + Id + '\pgs';
end;

function UnrealSelected(Version: String): Boolean;
var
  Id: String;
begin
  Id := 'ue' + Version;
  StringChangeEx(Id, '.', '', True);
  Result := WizardIsComponentSelected(Id + '\vgs') or WizardIsComponentSelected(Id + '\pgs');
end;

{ The engines in UnrealEngines ("5.8, 5.9"). }
procedure ReadEngines;
var
  List, Item: String;
  P, N: Integer;
begin
  List := '{#UnrealEngines}';
  N := 0;
  while List <> '' do
  begin
    P := Pos(',', List);
    if P = 0 then
      P := Length(List) + 1;
    Item := Trim(Copy(List, 1, P - 1));
    Delete(List, 1, P);
    if Item <> '' then
    begin
      SetArrayLength(Engines, N + 1);
      Engines[N] := Item;
      N := N + 1;
    end;
  end;
end;

{ Ticks the plugins of the applications found, and adds a folder page after the components
  page for each engine that is not installed. }
procedure InitializeWizard;
var
  I, After: Integer;
  Found: String;
begin
  ReadEngines;
  SetArrayLength(EnginePages, GetArrayLength(Engines));
  Found := '';
#ifdef MaxYear
  if HasMax then
    Found := Found + ',max';
#endif
#ifdef HoudiniVersion
  if HasHoudini then
    Found := Found + ',houdini';
#endif
  After := wpSelectComponents;
  for I := 0 to GetArrayLength(Engines) - 1 do
    if HasUnreal(Engines[I]) then
      Found := Found + ',' + UnrealComponents(Engines[I])
    else
    begin
      EnginePages[I] := CreateInputDirPage(After, 'Unreal Engine ' + Engines[I],
        'Where is Unreal Engine ' + Engines[I] + ' installed?',
        'It was not found on this computer. Select the engine''s folder, the one that holds ' +
        'its Engine folder, and click Next.', False, '');
      EnginePages[I].Add('');
      EnginePages[I].Values[0] := ExpandConstant('{commonpf}\Epic Games\UE_') + Engines[I];
      After := EnginePages[I].ID;
    end;
  if Found <> '' then
    WizardSelectComponents(Copy(Found, 2, Length(Found)));
end;

{ An engine's folder page shows only when its plugins are ticked. }
function ShouldSkipPage(PageID: Integer): Boolean;
var
  I: Integer;
begin
  Result := False;
  for I := 0 to GetArrayLength(EnginePages) - 1 do
    if (EnginePages[I] <> nil) and (EnginePages[I].ID = PageID) then
      Result := not UnrealSelected(Engines[I]);
end;

{ The folder given must be an engine's. Silent installs check it too: they pass through
  the pages they do not skip, so an engine not found and not given aborts the install. }
function NextButtonClick(CurPageID: Integer): Boolean;
var
  I: Integer;
begin
  Result := True;
  for I := 0 to GetArrayLength(EnginePages) - 1 do
    if (EnginePages[I] <> nil) and (EnginePages[I].ID = CurPageID)
       and not DirExists(AddBackslash(EnginePages[I].Values[0]) + 'Engine\Plugins') then
    begin
      MsgBox('That folder has no Engine\Plugins folder. Select the folder Unreal Engine ' +
        Engines[I] + ' is installed in.', mbError, MB_OK);
      Result := False;
    end;
end;

{ The components page shows where each plugin will go, and which applications were not found. }
procedure CurPageChanged(CurPageID: Integer);
var
  I: Integer;
  Caption, Version, Note: String;
begin
  if CurPageID <> wpSelectComponents then
    Exit;
  for I := 0 to WizardForm.ComponentsList.Items.Count - 1 do
  begin
    Caption := WizardForm.ComponentsList.ItemCaption[I];
    if Pos(' (', Caption) > 0 then
      Continue; { noted on an earlier visit }
    Note := '';
    if Pos('3ds Max', Caption) = 1 then
    begin
      Note := ExpandConstant('{userappdata}\Autodesk\ApplicationPlugins');
      if not HasMax then
        Note := 'not found; installs to ' + Note;
    end
    else if Pos('Houdini', Caption) = 1 then
    begin
      Note := HoudiniPackages('');
      if not HasHoudini then
        Note := 'not found; installs to ' + Note;
    end
    else if Pos('Unreal Engine ', Caption) = 1 then
    begin
      Version := Copy(Caption, 15, Length(Caption));
      if HasUnreal(Version) then
        Note := UnrealPlugins(Version)
      else
        Note := 'not found; its folder is asked next';
    end;
    if Note <> '' then
      WizardForm.ComponentsList.ItemCaption[I] := Caption + '  (' + Note + ')';
  end;
end;
