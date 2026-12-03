[Setup]
AppId={{6A8DB727-CCAD-4E62-B8E3-F2C8AAE9FBEA}
AppName=WWMM Remote Host
AppVersion={#AppVersion}
DefaultDirName={commonpf64}\WWMM Remote Host
UsePreviousAppDir=no
DisableDirPage=yes
DisableProgramGroupPage=yes
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
UninstallFilesDir={commonpf64}\WWMM Remote Host\Uninstall
OutputDir={#Output}
OutputBaseFilename=wwmm-host-setup
Compression=lzma2/fast
CloseApplications=no
RestartApplications=no

[Files]
Source: "{#HostFiles}\*"; DestDir: "{commonpf64}\WWMM Remote Host"; Flags: ignoreversion recursesubdirs

[Registry]
Root: HKLM64; Subkey: "SOFTWARE\WWMM Remote\Console"; Flags: uninsdeletekey

[Code]
function HostExe(): String;
begin
  Result := ExpandConstant('{commonpf64}\WWMM Remote Host\wwmm-session-host.exe');
end;

function RunHost(Args: String): Boolean;
var Code: Integer;
begin
  Result := Exec(HostExe(), Args, ExtractFileDir(HostExe()), SW_HIDE, ewWaitUntilTerminated, Code) and (Code = 0);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  if FileExists(HostExe()) and not RunHost('--stop-service') then
    Result := '无法停止旧版 WWMM Remote Host 服务。';
end;

procedure CurStepChanged(Step: TSetupStep);
var Owner, Client: String;
begin
  if Step <> ssPostInstall then exit;
  Owner := ExpandConstant('{param:WWMMOwner|}');
  Client := ExpandConstant('{param:WWMMClient|}');
  if (StrToIntDef(Owner, 0) <= 0) or (Client = '') or (Pos('"', Client) <> 0) or
     not RunHost('--enroll ' + Owner + ' "' + Client + '"') or not RunHost('--start-service') then
    RaiseException('无法注册 Windows 会话服务。');
end;

procedure CurUninstallStepChanged(Step: TUninstallStep);
begin
  if (Step = usUninstall) and not RunHost('--remove-service') then
    RaiseException('无法移除 WWMM Remote Host 服务。');
end;
