[Setup]
AppId={{2E5C8B9E-F592-4C2F-A37D-FECAFA4F5342}
AppName=WWMM Remote
AppVersion={#AppVersion}
VersionInfoVersion={#AppVersion}.{#BuildNumber}
DefaultDirName={localappdata}\Programs\WWMM Remote
PrivilegesRequired=lowest
DisableDirPage=yes
DisableProgramGroupPage=yes
DisableReadyPage=no
UninstallDisplayIcon={app}\WWMM Remote.exe
WizardStyle=modern
SetupIconFile={#AppIcon}
OutputDir={#Output}
OutputBaseFilename=install
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
Compression=lzma2/fast
SolidCompression=no
CloseApplications=no
RestartApplications=no
AppMutex=Local\WWMMRemote-Desktop

[Languages]
Name: "zh"; MessagesFile: "compiler:Languages\ChineseSimplified.isl"
Name: "en"; MessagesFile: "compiler:Default.isl"

[Files]
Source: "{#X64}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{userprograms}\WWMM Remote"; Filename: "{app}\WWMM Remote.exe"

[Registry]
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueName: "WWMM Remote"; ValueType: none; Flags: uninsdeletevalue dontcreatekey

[Run]
Filename: "{app}\wwmm-vdd-setup.exe"; Parameters: "install"; Description: "安装虚拟显示器驱动（用于无屏主机/合盖远程，需管理员权限）"; Flags: postinstall skipifsilent unchecked runasoriginaluser shellexec waituntilterminated; Check: HasVirtualDisplayDriverPayload
Filename: "{app}\WWMM Remote.exe"; Description: "{cm:LaunchProgram,WWMM Remote}"; Flags: nowait postinstall skipifsilent

[Code]
var
  VirtualDisplayRestartNeeded: Boolean;

function HasVirtualDisplayDriverPayload: Boolean;
begin
  Result := FileExists(ExpandConstant('{app}\vdd\wwmmvdd.cer'));
end;

function IsVirtualDisplayDriverInstalled: Boolean;
var
  Instances: TArrayOfString;
  I: Integer;
  HardwareIds: String;
begin
  Result := RegKeyExists(HKLM64, 'SOFTWARE\WWMMRemoteVirtualDisplay') or
    RegKeyExists(HKLM64, 'SYSTEM\CurrentControlSet\Services\WWMMVirtualDisplay');
  if Result then
    exit;
  Result := RegGetSubkeyNames(HKLM64, 'SYSTEM\CurrentControlSet\Enum\ROOT\WWMMVirtualDisplay', Instances) and
    (GetArrayLength(Instances) > 0);
  if Result then
    exit;
  if RegGetSubkeyNames(HKLM64, 'SYSTEM\CurrentControlSet\Enum\ROOT\DISPLAY', Instances) then
    for I := 0 to GetArrayLength(Instances) - 1 do
      if RegQueryMultiStringValue(HKLM64, 'SYSTEM\CurrentControlSet\Enum\ROOT\DISPLAY\' + Instances[I],
        'HardwareID', HardwareIds) and (Pos(#0 + 'ROOT\WWMMVIRTUALDISPLAY' + #0, #0 + Uppercase(HardwareIds) + #0) > 0) then
      begin
        Result := True;
        exit;
      end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  ResultCode: Integer;
  ErrorMessage: String;
begin
  { UninstallRun 的 Check 在安装时求值，这里在卸载文件之前检查实时驱动状态。 }
  if (CurUninstallStep <> usUninstall) or not IsVirtualDisplayDriverInstalled then
    exit;
  ErrorMessage := '';
  if not ShellExec('runas', ExpandConstant('{app}\wwmm-vdd-setup.exe'), 'uninstall --quiet',
    ExpandConstant('{app}'), SW_HIDE, ewWaitUntilTerminated, ResultCode) then
  begin
    if ResultCode = 1223 then
      ErrorMessage := '已取消卸载虚拟显示器驱动的管理员授权。'
    else
      ErrorMessage := '无法启动虚拟显示器驱动卸载工具（Windows 错误 ' + IntToStr(ResultCode) + '）。';
  end
  else if ResultCode = 3010 then
    VirtualDisplayRestartNeeded := True
  else if ResultCode <> 0 then
    ErrorMessage := '无法清理虚拟显示器驱动（退出码 ' + IntToStr(ResultCode) + '）。';
  if ErrorMessage <> '' then
  begin
    Log(ErrorMessage);
    SuppressibleMsgBox(ErrorMessage, mbError, MB_OK, IDOK);
    Abort;
  end;
end;

function UninstallNeedRestart: Boolean;
begin
  Result := VirtualDisplayRestartNeeded;
end;
