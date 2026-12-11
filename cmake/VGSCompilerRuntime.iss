; Shared prerequisite for the three x64 installers. Included before application files.
#if !FileExists(MyAppPathToInclude + "\vc_redist.x64.exe")
  #error The deploy folder has no vc_redist.x64.exe: run deploy.ps1 again.
#endif
#define VGSCompilerRuntimeVersion GetVersionNumbersString(MyAppPathToInclude + "\vc_redist.x64.exe")

[Files]
Source: "{#MyAppPathToInclude}\vc_redist.x64.exe"; DestDir: "{tmp}"; Flags: deleteafterinstall; Check: VGSCompilerRuntimeNeeded; AfterInstall: InstallVGSCompilerRuntime

[Code]
var
  VGSRuntimeRestartRequired: Boolean;

function VGSCompilerRuntimeNeeded: Boolean;
var
  Installed: Cardinal;
  InstalledString: String;
  InstalledVersion, RequiredVersion: Int64;
begin
  Result := True;
  if not RegQueryDWordValue(HKLM64, 'SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64', 'Installed', Installed) then Exit;
  if Installed <> 1 then Exit;
  if not RegQueryStringValue(HKLM64, 'SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64', 'Version', InstalledString) then Exit;
  if (Length(InstalledString) > 0) and (Lowercase(Copy(InstalledString, 1, 1)) = 'v') then
    Delete(InstalledString, 1, 1);
  if not StrToVersion(InstalledString, InstalledVersion) then Exit;
  if not StrToVersion('{#VGSCompilerRuntimeVersion}', RequiredVersion) then Exit;
  Result := ComparePackedVersion(InstalledVersion, RequiredVersion) < 0;
end;

procedure InstallVGSCompilerRuntime;
var
  ResultCode: Integer;
begin
  if not Exec(ExpandConstant('{tmp}\vc_redist.x64.exe'), '/install /quiet /norestart', '', SW_HIDE, ewWaitUntilTerminated, ResultCode) then
    RaiseException('Could not start the Microsoft Visual C++ Redistributable.');
  if ResultCode = 3010 then
    VGSRuntimeRestartRequired := True
  else if ResultCode <> 0 then
    RaiseException(Format('Microsoft Visual C++ Redistributable failed (exit code %d).', [ResultCode]));
end;

function NeedRestart: Boolean;
begin
  Result := VGSRuntimeRestartRequired;
end;
