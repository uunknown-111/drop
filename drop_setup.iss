[Setup]
AppId={{8F3B9C12-4A6D-4E81-9F14-7D2C5E9B1A03}
AppName=Drop
AppVersion=2.2.0
AppPublisher=Drop
DefaultDirName={localappdata}\Drop
DefaultGroupName=Drop
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir=installer
OutputBaseFilename=Drop-Setup
SetupIconFile=assets\drop.ico
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
UninstallDisplayIcon={app}\Drop.exe

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
Source: "build\Release\Drop.exe"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\Drop"; Filename: "{app}\Drop.exe"
Name: "{autodesktop}\Drop"; Filename: "{app}\Drop.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\Drop.exe"; Description: "{cm:LaunchProgram,Drop}"; Flags: nowait postinstall skipifsilent

[UninstallDelete]
Type: filesandordirs; Name: "{localappdata}\Drop\staging"
