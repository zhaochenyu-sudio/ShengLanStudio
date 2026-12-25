; 声澜 Studio 2.7.0 Windows 安装脚本（Inno Setup 6.7.4+）
; 特性：简体中文界面、完整用户协议、可自定义安装目录、覆盖升级、卸载程序、快捷方式
; 2.7.0 起同时安装并注册声澜自研 ASIO 驱动（ShengLanAsio.dll）

#define AppName "声澜 Studio"
#define AppVersion "2.9.0"
#define AppPublisher "声澜 Studio"
#define AppExeName "声澜 Studio.exe"
#define ProjectRoot "..\build\ShengLanStudio_artefacts\Release"
#define AsioDriverDll "..\build_asio\ShengLanAsio.dll"

[Setup]
AppId={{8F3B0E6A-4E2A-4A4C-9E8D-3E1D1C1A2400}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher={#AppPublisher}
AppComments=专业音频工作站 · 编曲 / 现场混音 / AI 辅助 / Warp 保音高拉伸
VersionInfoVersion=2.9.0.0
VersionInfoProductName={#AppName}
VersionInfoProductVersion={#AppVersion}
VersionInfoDescription={#AppName} 安装程序
VersionInfoCompany={#AppPublisher}
VersionInfoCopyright=Copyright (C) 2026 {#AppPublisher}
DefaultDirName={autopf}\ShengLan Studio
DefaultGroupName={#AppName}
DisableDirPage=no
DisableProgramGroupPage=yes
AllowNoIcons=yes
UsePreviousAppDir=yes
UsePreviousGroup=yes
DirExistsWarning=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
WizardStyle=modern
SetupIconFile=icon.ico
UninstallDisplayIcon={app}\{#AppExeName}
UninstallDisplayName={#AppName} {#AppVersion}
LicenseFile=用户协议.txt
OutputDir=..\dist
OutputBaseFilename=ShengLanStudio-2.9.0-Setup
Compression=lzma2/max
SolidCompression=yes
LZMANumBlockThreads=4
ShowLanguageDialog=no
CloseApplications=yes
RestartApplications=no

[Languages]
Name: "chinesesimplified"; MessagesFile: "ChineseSimplified.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: checkedonce

[Files]
Source: "{#ProjectRoot}\{#AppExeName}"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#ProjectRoot}\onnxruntime.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#ProjectRoot}\onnxruntime_providers_shared.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#ProjectRoot}\models\*"; DestDir: "{app}\models"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#ProjectRoot}\Resources\*"; DestDir: "{app}\Resources"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "icon.ico"; DestDir: "{app}"; Flags: ignoreversion
Source: "用户协议.txt"; DestDir: "{app}\docs"; Flags: ignoreversion
; 声澜自研 64 位 ASIO 驱动先随软件安装到用户目录，安装结束后通过提权步骤复制到系统 ASIO 目录并注册
Source: "{#AsioDriverDll}"; DestDir: "{app}\driver"; DestName: "ShengLanAsio.dll"; Flags: ignoreversion restartreplace

[Icons]
Name: "{group}\{#AppName}"; Filename: "{app}\{#AppExeName}"; IconFilename: "{app}\icon.ico"; WorkingDir: "{app}"
Name: "{group}\卸载 {#AppName}"; Filename: "{uninstallexe}"
Name: "{group}\用户协议"; Filename: "{app}\docs\用户协议.txt"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\{#AppExeName}"; IconFilename: "{app}\icon.ico"; WorkingDir: "{app}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#AppExeName}"; Description: "{cm:LaunchProgram,{#StringChange(AppName, '&', '&&')}}"; Flags: nowait postinstall skipifsilent

[Code]
function RunElevatedAndWait(const ExePath, Params: String; var ResultCode: Integer): Boolean;
begin
  Result := ShellExec('runas', ExePath, Params, '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  ResultCode: Integer;
  Cmd, SrcDll, DstDll: String;
begin
  if CurStep = ssPostInstall then
  begin
    if IsWin64 then
    begin
      SrcDll := ExpandConstant('{app}\driver\ShengLanAsio.dll');
      DstDll := ExpandConstant('{commonpf}\Common Files\ASIO\ShengLanAsio.dll');
      if FileExists(SrcDll) then
      begin
        Cmd := '/c mkdir "' + ExtractFileDir(DstDll) + '" >nul 2>nul & copy /Y "' + SrcDll + '" "' + DstDll + '" >nul & "' + ExpandConstant('{sys}\regsvr32.exe') + '" /s "' + DstDll + '"';
        if RunElevatedAndWait(ExpandConstant('{sys}\cmd.exe'), Cmd, ResultCode) then
        begin
          Log('安装并注册声澜 ASIO 驱动: ' + DstDll + ' exit=' + IntToStr(ResultCode));
          if (ResultCode <> 0) and (not WizardSilent) then
            MsgBox('声澜 ASIO 驱动注册失败（错误码 ' + IntToStr(ResultCode) + '）。软件主体仍可使用，但音频设置中不会出现声澜 ASIO。', mbError, MB_OK);
        end
        else if not WizardSilent then
          MsgBox('未能获取管理员权限来安装声澜 ASIO 驱动。软件主体仍可使用，稍后可用管理员身份重新运行安装程序。', mbInformation, MB_OK);
      end;
    end;
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  R1, R2: Integer;
  DstDll: String;
begin
  if CurUninstallStep = usUninstall then
  begin
    if IsWin64 then
    begin
      DstDll := ExpandConstant('{commonpf}\Common Files\ASIO\ShengLanAsio.dll');
      if FileExists(DstDll) then
      begin
        // 先以管理员身份直接调用 regsvr32 注销，再单独提权删除文件，避免 cmd 引号解析导致静默失败
        RunElevatedAndWait(ExpandConstant('{sys}\regsvr32.exe'), '/u /s "' + DstDll + '"', R1);
        Log('注销声澜 ASIO 驱动 exit=' + IntToStr(R1));
        RunElevatedAndWait(ExpandConstant('{sys}\cmd.exe'), '/c del /f /q "' + DstDll + '"', R2);
        Log('删除声澜 ASIO 驱动 exit=' + IntToStr(R2));
      end;
    end;
  end;
end;

[UninstallDelete]
Type: filesandordirs; Name: "{app}\models"
Type: filesandordirs; Name: "{app}\Resources"
Type: filesandordirs; Name: "{app}\docs"
Type: filesandordirs; Name: "{app}\driver"
