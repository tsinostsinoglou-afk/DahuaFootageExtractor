; Optional Inno Setup script to build a single-file Setup.exe
; Requires Inno Setup 6 (https://jrsoftware.org/isinfo.php) after running build.ps1

#define MyAppName "Dahua NVR Footage Extractor"
#define MyAppVersion "1.0.0"
#define MyAppExeName "DahuaFootageExtractor.exe"

[Setup]
AppId={{8F64B4A7-9C35-48E7-A4B8-79A06C4A1D21}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
DefaultDirName={localappdata}\DahuaFootageExtractor
DefaultGroupName={#MyAppName}
PrivilegesRequired=lowest
OutputDir=..\dist
OutputBaseFilename=DahuaFootageExtractor_Setup
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
Source: "..\dist\DahuaFootageExtractor\DahuaFootageExtractor.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\DahuaFootageExtractor\bin\ffmpeg.exe"; DestDir: "{app}\bin"; Flags: ignoreversion
Source: "..\dist\DahuaFootageExtractor\bin\ffprobe.exe"; DestDir: "{app}\bin"; Flags: ignoreversion

[Icons]
Name: "{group}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#MyAppExeName}"; Description: "{cm:LaunchProgram,{#StringChange(MyAppName, '&', '&&')}}"; Flags: nowait postinstall skipifsilent
