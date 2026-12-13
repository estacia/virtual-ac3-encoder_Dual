; Project 5.1 installer (Inno Setup 6). Per-user install, no admin required.
; Build:  ISCC.exe /DAppVersion=1.0.0 /DSourceDir=<dist> /O. installer\virtual-ac3-encoder.iss
#ifndef AppVersion
  #define AppVersion "1.0.0"
#endif
#ifndef SourceDir
  #define SourceDir "..\dist"
#endif

[Setup]
CloseApplications=yes
RestartApplications=no
AppId={{B3D7F2A1-6C84-4E59-9A0F-2D7C1E8B4A60}
AppName=Project 5.1
AppVersion={#AppVersion}
AppPublisher=Estacia
AppPublisherURL=https://github.com/estacia/virtual-ac3-encoder_Dual
AppSupportURL=https://github.com/estacia/virtual-ac3-encoder_Dual/issues
DefaultDirName={localappdata}\Project 5.1
DefaultGroupName=Project 5.1
PrivilegesRequired=lowest
DisableProgramGroupPage=yes
WizardStyle=modern
Compression=lzma2
SolidCompression=yes
SetupIconFile=project51.ico
OutputBaseFilename=project-5.1-setup-{#AppVersion}
UninstallDisplayName=Project 5.1 {#AppVersion}

[Files]
Source: "{#SourceDir}\engine.exe";        DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\control_center.exe"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#SourceDir}\*.dll";             DestDir: "{app}"; Flags: ignoreversion
Source: "app.ico";                        DestDir: "{app}"; Flags: ignoreversion
Source: "project51.ico";                   DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\supervisor.vbs";    DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\stop-engine.ps1";   DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\QUICKSTART.txt";    DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\README.md";         DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\LICENSE";           DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\NOTICE.md";         DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\scripts\*";         DestDir: "{app}\scripts"; Flags: ignoreversion recursesubdirs
Source: "refresh-taskbar-icons.ps1";          DestDir: "{app}"; Flags: ignoreversion
; Don't overwrite the user's settings on upgrade:
Source: "{#SourceDir}\virtual-ac3-encoder.conf"; DestDir: "{app}"; Flags: onlyifdoesntexist

[InstallDelete]
; Remove legacy supervisor startup shortcuts from earlier versions
Type: files; Name: "{userstartup}\Dolby Control Center.lnk"
Type: files; Name: "{userstartup}\Virtual AC3 Encoder.lnk"
Type: files; Name: "{userstartup}\Virtual AC3 Control Center.lnk"
Type: files; Name: "{userstartup}\Project 5.1.lnk"
Type: filesandordirs; Name: "{userprograms}\Dolby Control Center"

[Icons]
; Autostart minimized to system tray at logon:
Name: "{userstartup}\Project 5.1"; Filename: "{app}\control_center.exe"; Parameters: "--minimized"; WorkingDir: "{app}"; IconFilename: "{app}\project51.ico"
; Start Menu:
Name: "{group}\Project 5.1";  Filename: "{app}\control_center.exe"; WorkingDir: "{app}"; IconFilename: "{app}\project51.ico"
Name: "{group}\Edit config";           Filename: "{win}\notepad.exe"; Parameters: """{app}\virtual-ac3-encoder.conf"""
Name: "{group}\View log";              Filename: "{win}\notepad.exe"; Parameters: """{app}\engine.log"""
Name: "{group}\List audio devices";    Filename: "{cmd}"; Parameters: "/k """"{app}\engine.exe"""" --list"
Name: "{group}\Quick start";           Filename: "{app}\QUICKSTART.txt"
Name: "{group}\Get VB-CABLE (required virtual cable)"; Filename: "https://vb-audio.com/Cable/"
Name: "{group}\Project page";          Filename: "https://github.com/estacia/virtual-ac3-encoder_Dual"
Name: "{group}\Uninstall Project 5.1"; Filename: "{uninstallexe}"; IconFilename: "{app}\project51.ico"

[Run]
; Refresh any existing pinned taskbar shortcut before launching the upgraded application:
Filename: "{sys}\WindowsPowerShell\v1.0\powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -File ""{app}\refresh-taskbar-icons.ps1"" -AppDir ""{app}"""; Flags: runhidden waituntilterminated
; Launch the Control Center automatically upon installation:
Filename: "{app}\control_center.exe"; Description: "Launch Project 5.1"; Flags: nowait postinstall skipifsilent
Filename: "{app}\QUICKSTART.txt"; Description: "Open the quick start (VB-CABLE setup)"; Flags: postinstall shellexec skipifsilent unchecked

[UninstallRun]
; Stop the running engine + control center before files are removed.
Filename: "powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -File ""{app}\stop-engine.ps1"""; Flags: runhidden; RunOnceId: "StopEngine"

[UninstallDelete]
Type: files; Name: "{app}\engine.log"
Type: files; Name: "{app}\ac3-control.ini"
Type: files; Name: "{app}\app.ico"
Type: files; Name: "{app}\project51.ico"
Type: files; Name: "{userstartup}\Dolby Control Center.lnk"
Type: files; Name: "{userstartup}\Virtual AC3 Control Center.lnk"
