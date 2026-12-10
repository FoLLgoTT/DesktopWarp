; Inno Setup script for DesktopWarp (https://jrsoftware.org/isinfo.php, version 6.3 or newer).
; Build:  cmake --build build --target installer
;    or:  ISCC installer\DesktopWarp.iss  (after building DesktopWarpUIA)
;
; Installs the UIAccess build, so the warp also covers the Start menu, search and the taskbar while the Start menu is
; open. Windows only grants UIAccess to signed programs in a secure folder, therefore setup
;   - installs to Program Files (not changeable),
;   - signs DesktopWarp.exe on this computer with a self-signed certificate that it trusts, then deletes the private
;     key (tools\UIAccessCert.ps1); the uninstaller removes the certificate again.
; The configuration lives in %APPDATA%\DesktopWarp\DesktopWarp.ini and is kept on uninstall.

#ifndef AppVersion
  #define AppVersion "1.4.3"
#endif
#ifndef BuildDir
  #define BuildDir "..\build"
#endif

[Setup]
AppId={{8936856B-DB11-4E69-8E4A-F52E3CC8DD47}
AppName=DesktopWarp
AppVersion={#AppVersion}
AppVerName=DesktopWarp {#AppVersion}
AppComments=Warps the Windows desktop for curved projection screens
AppPublisher=DesktopWarp
DefaultDirName={autopf}\DesktopWarp
DisableDirPage=yes
DisableProgramGroupPage=yes
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.19041
OutputDir={#BuildDir}\installer
OutputBaseFilename=DesktopWarp-Setup-{#AppVersion}
SetupIconFile=..\res\DesktopWarp.ico
UninstallDisplayIcon={app}\DesktopWarp.exe
UninstallDisplayName=DesktopWarp
WizardStyle=modern
Compression=lzma2
SolidCompression=yes
; The running instance is closed in PrepareToInstall; the Restart Manager would not be able to restart a UIAccess
; program anyway (it uses CreateProcess).
CloseApplications=no
RestartApplications=no
; HKCU is only touched for the "Start with Windows" entry of the installing user.
UsedUserAreasWarning=no

[Tasks]
Name: autostart; Description: "Start DesktopWarp with Windows"
Name: desktopicon; Description: "{cm:CreateDesktopIcon}"; Flags: unchecked

[Files]
; UIAccessCert.ps1 must come first: it is used by the AfterInstall of the exe.
Source: "..\tools\UIAccessCert.ps1"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\DesktopWarpUIA.exe"; DestDir: "{app}"; DestName: "DesktopWarp.exe"; Flags: ignoreversion; AfterInstall: SignExe
; Template for %APPDATA%\DesktopWarp\DesktopWarp.ini, copied by the program on first start.
Source: "..\DesktopWarp.ini"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\README.md"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\DesktopWarp"; Filename: "{app}\DesktopWarp.exe"; Comment: "Warps the desktop for curved screens"
Name: "{autodesktop}\DesktopWarp"; Filename: "{app}\DesktopWarp.exe"; Tasks: desktopicon

[Run]
; UIAccess programs must be started with ShellExecute (shellexec), as the installing user (not elevated).
; The program writes "Start with Windows" itself, the same way as its tray menu does.
Filename: "{app}\DesktopWarp.exe"; Parameters: "--autostart on"; Flags: shellexec waituntilterminated runasoriginaluser; Tasks: autostart; Check: IsSigned; StatusMsg: "Enabling start with Windows..."
Filename: "{app}\DesktopWarp.exe"; Parameters: "--autostart off"; Flags: shellexec waituntilterminated runasoriginaluser; Tasks: not autostart; Check: IsSigned
Filename: "{app}\DesktopWarp.exe"; Description: "Start DesktopWarp now"; Flags: shellexec nowait postinstall runasoriginaluser; Check: IsSigned

[UninstallRun]
Filename: "{sys}\WindowsPowerShell\v1.0\powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -File ""{app}\UIAccessCert.ps1"" -Remove"; Flags: runhidden waituntilterminated; RunOnceId: "RemoveCertificate"

[Code]
const
  RunKey = 'Software\Microsoft\Windows\CurrentVersion\Run';
  ApprovedKey = 'Software\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run';
  AppMutexName = 'Local\DesktopWarp.SingleInstance';
  WM_CLOSE = $0010;

var
  Signed: Boolean;

function IsSigned: Boolean;
begin
  Result := Signed;
end;

{ Asks a running DesktopWarp to quit (its control window handles WM_CLOSE) and waits up to 5 seconds. }
function CloseRunningApp: Boolean;
var
  Wnd: HWND;
  I: Integer;
begin
  Result := not CheckForMutexes(AppMutexName);
  if Result then
	Exit;
  Wnd := FindWindowByClassName('DesktopWarpControl');
  Log(Format('DesktopWarp is running, asking it to quit (window %d).', [Wnd]));
  if Wnd <> 0 then
	PostMessage(Wnd, WM_CLOSE, 0, 0);
  for I := 1 to 50 do
  begin
	Sleep(100);
	if not CheckForMutexes(AppMutexName) then
	begin
	  Log(Format('DesktopWarp quit after %d ms.', [I * 100]));
	  Result := True;
	  Exit;
	end;
  end;
  Log('DesktopWarp did not quit.');
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  if not CloseRunningApp then
	Result := 'DesktopWarp is still running. Quit it (tray icon > Quit or Ctrl+Alt+Shift+Q) and try again.';
end;

procedure SignExe;
var
  ResultCode: Integer;
  LogFile, Output: String;
  Lines: AnsiString;
begin
  LogFile := ExpandConstant('{tmp}\sign.log');
  Signed := Exec(ExpandConstant('{cmd}'),
	'/c ""' + ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe') + '" -NoProfile -ExecutionPolicy Bypass -File "' +
	ExpandConstant('{app}\UIAccessCert.ps1') + '" -Sign "' + ExpandConstant('{app}\DesktopWarp.exe') + '" > "' + LogFile + '" 2>&1"',
	'', SW_HIDE, ewWaitUntilTerminated, ResultCode) and (ResultCode = 0);
  if LoadStringFromFile(LogFile, Lines) then
	Output := String(Lines);
  Log('UIAccessCert.ps1: ' + Output);
  if not Signed then
	SuppressibleMsgBox('DesktopWarp could not be signed, Windows will refuse to start it ' +
	  '(UIAccess requires a trusted signature).' + #13#10 + #13#10 + Output, mbError, MB_OK, IDOK);
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Value: String;
begin
  if CurUninstallStep = usUninstall then
  begin
	if not CloseRunningApp then
	  SuppressibleMsgBox('DesktopWarp is still running and cannot be removed completely. Quit it and run the uninstaller again.',
		mbError, MB_OK, IDOK);
	{ Remove "Start with Windows" if it points to this installation (set by setup or by the tray menu). }
	if RegQueryStringValue(HKCU, RunKey, 'DesktopWarp', Value) and
	   (Pos(Lowercase(ExpandConstant('{app}\DesktopWarp.exe')), Lowercase(Value)) > 0) then
	begin
	  RegDeleteValue(HKCU, RunKey, 'DesktopWarp');
	  RegDeleteValue(HKCU, ApprovedKey, 'DesktopWarp');
	end;
  end;
end;
