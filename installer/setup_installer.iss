#define MyAppName "CLIENIX - Client Management System"
#ifndef MyAppVersion
  #define MyAppVersion "1.0.3"
#endif
#define MyAppPublisher "CLIENIX"
#define MyAppExeName "CLIENIX.exe"
#ifndef StageDir
  #define StageDir "stage_app"
#endif

[Setup]
AppId={{8F6A9D20-41B8-4E2A-B49F-73C192A0E102}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher={#MyAppPublisher}
DefaultDirName={localappdata}\Programs\CLIENIX
DisableDirPage=no
DefaultGroupName=CLIENIX
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
OutputDir=dist
OutputBaseFilename=CLIENIX Setup
SetupIconFile={#StageDir}\clienix.ico
UninstallDisplayIcon={app}\{#MyAppExeName}
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
CloseApplications=yes
RestartApplications=yes
CloseApplicationsFilter=CLIENIX.exe

[Languages]
#if FileExists(CompilerPath + "Languages\Arabic.isl")
Name: "arabic"; MessagesFile: "compiler:Languages\Arabic.isl"
#endif
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\CLIENIX"; Filename: "{app}\{#MyAppExeName}"; IconFilename: "{app}\clienix.ico"
Name: "{autodesktop}\CLIENIX"; Filename: "{app}\{#MyAppExeName}"; IconFilename: "{app}\clienix.ico"; Tasks: desktopicon

[Run]
Filename: "{app}\{#MyAppExeName}"; Description: "{cm:LaunchProgram,{#StringChange(MyAppName, '&', '&&')}}"; Flags: nowait postinstall skipifsilent
Filename: "{app}\{#MyAppExeName}"; Flags: nowait; Check: ShouldAutoRelaunch

[Code]
function ShouldAutoRelaunch: Boolean;
begin
  Result := ExpandConstant('{param:RELAUNCH|0}') = '1';
end;
