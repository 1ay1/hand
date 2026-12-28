; hand's Windows installer (Inno Setup 6): per user, no administrator.
; Installs into %LOCALAPPDATA%\Programs\hand, a Start menu entry, optionally a
; desktop icon and `hand` on the user's PATH; Settings > Apps uninstalls it.
; tools/package.sh compiles it: iscc /DVersion=0.6.10 /DArch=x64|arm64 /DSrc=... /DOut=...

#ifndef Version
  #define Version "0.6.10"
#endif
#ifndef Arch
  #define Arch "x64"
#endif

[Setup]
AppId={{6B0E5C9A-3F7D-4E21-9A55-1D8C2F4B7E10}
AppName=hand
AppVersion={#Version}
AppVerName=hand {#Version}
AppPublisher=hand
AppPublisherURL=https://github.com/1ay1/hand
AppSupportURL=https://github.com/1ay1/hand/issues
AppUpdatesURL=https://github.com/1ay1/hand/releases
VersionInfoVersion={#Version}
; per user: no UAC prompt; {autopf} is %LOCALAPPDATA%\Programs
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
DefaultDirName={autopf}\hand
DisableProgramGroupPage=yes
DisableDirPage=auto
ChangesEnvironment=yes
#if Arch == "arm64"
ArchitecturesAllowed=arm64
ArchitecturesInstallIn64BitMode=arm64
#else
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
#endif
MinVersion=10.0.17763
SetupIconFile=hand.ico
UninstallDisplayIcon={app}\hand.exe
UninstallDisplayName=hand
WizardStyle=modern
Compression=lzma2/max
SolidCompression=yes
OutputDir={#Out}
OutputBaseFilename=hand-{#Version}-windows-{#Arch}-setup
LicenseFile={#Src}\LICENSE
CloseApplications=yes

[Tasks]
Name: "desktopicon"; Description: "Create a &desktop icon"; GroupDescription: "Shortcuts:"; Flags: unchecked
Name: "addtopath"; Description: "Add hand to my &PATH (run it as ""hand"" from any shell)"; GroupDescription: "Command line:"

[Files]
Source: "{#Src}\hand.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Src}\LICENSE"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Src}\README.md"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\hand"; Filename: "{app}\hand.exe"; WorkingDir: "{%USERPROFILE}"; Comment: "A terminal, and only a terminal. Probably the most beautiful in the world. Definitely the fastest."
Name: "{autodesktop}\hand"; Filename: "{app}\hand.exe"; WorkingDir: "{%USERPROFILE}"; Tasks: desktopicon

[Run]
Filename: "{app}\hand.exe"; WorkingDir: "{%USERPROFILE}"; Description: "Open hand"; Flags: nowait postinstall skipifsilent

[Code]
const EnvKey = 'Environment';

function PathHas(const Path, Dir: string): Boolean;
begin
  Result := Pos(';' + Lowercase(Dir) + ';', ';' + Lowercase(Path) + ';') > 0;
end;

procedure CurStepChanged(CurStep: TSetupStep);
var Path: string;
begin
  if (CurStep = ssPostInstall) and WizardIsTaskSelected('addtopath') then begin
    if not RegQueryStringValue(HKCU, EnvKey, 'Path', Path) then Path := '';
    if not PathHas(Path, ExpandConstant('{app}')) then begin
      if (Path <> '') and (Copy(Path, Length(Path), 1) <> ';') then Path := Path + ';';
      RegWriteExpandStringValue(HKCU, EnvKey, 'Path', Path + ExpandConstant('{app}'));
    end;
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var Path, Dir: string; P: Integer;
begin
  if CurUninstallStep <> usPostUninstall then Exit;
  if not RegQueryStringValue(HKCU, EnvKey, 'Path', Path) then Exit;
  Dir := ExpandConstant('{app}');
  Path := ';' + Path + ';';
  P := Pos(';' + Lowercase(Dir) + ';', Lowercase(Path));
  if P = 0 then Exit;
  Delete(Path, P, Length(Dir) + 1);
  Path := Copy(Path, 2, Length(Path) - 2);
  RegWriteExpandStringValue(HKCU, EnvKey, 'Path', Path);
end;
