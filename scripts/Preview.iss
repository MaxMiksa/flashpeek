[Setup]
AppId=dev.flashpeek.windows
AppName=FlashPeek
AppVersion=@FLASHPEEK_VERSION@
DefaultDirName={localappdata}\Programs\FlashPeek
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
DisableProgramGroupPage=yes
CloseApplications=no
RestartApplications=no
ChangesEnvironment=yes
OutputDir=.
OutputBaseFilename=FlashPeek-Setup
SetupIconFile=FlashPeek\preview.ico
UninstallDisplayIcon={app}\preview.ico

[Tasks]
Name: addtopath; Description: "Add FlashPeek to my PATH (enables the flashpeek command)"
Name: hotkey; Description: "Enable the Space shortcut and start it when I sign in"; Flags: unchecked

[Files]
Source: "FlashPeek\*"; DestDir: "{app}"; Excludes: "install-manifest.json,\preview.ico"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "FlashPeek\preview-light.ico"; DestDir: "{app}"; DestName: "preview.ico"; Flags: ignoreversion; Check: not UseDarkIcon
Source: "FlashPeek\preview-dark.ico"; DestDir: "{app}"; DestName: "preview.ico"; Flags: ignoreversion; Check: UseDarkIcon
Source: "installer-input\install-manifest.json"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{userprograms}\FlashPeek"; Filename: "{app}\FlashPeek.exe"; WorkingDir: "{app}"; IconFilename: "{app}\preview.ico"

[Run]
Filename: "{app}\FlashPeekHotkey.exe"; Tasks: hotkey; Flags: nowait runhidden
Filename: "{app}\FlashPeekUpdater.exe"; Parameters: "--check-background"; Tasks: not hotkey; Flags: nowait runhidden

[Code]
const
  EnvKey = 'Environment';
  StateKey = 'Software\dev.flashpeek.windows';
  PathOwner = 'AddedToPath';
  RunKey = 'Software\Microsoft\Windows\CurrentVersion\Run';
  HotkeyName = 'FlashPeekHotkey';
  ThemeKey = 'Software\Microsoft\Windows\CurrentVersion\Themes\Personalize';

var
  DarkIcon: Boolean;

function IsSystemDarkTheme(): Boolean;
var
  Light: Cardinal;
begin
  Result := False;
  if RegQueryDWordValue(HKCU, ThemeKey, 'SystemUsesLightTheme', Light) then
    Result := Light = 0
  else if RegQueryDWordValue(HKCU, ThemeKey, 'AppsUseLightTheme', Light) then
    Result := Light = 0;
end;

function UseDarkIcon(): Boolean;
begin
  Result := DarkIcon;
end;

function SamePath(A, B: String): Boolean;
begin
  A := RemoveQuotes(Trim(A));
  B := RemoveQuotes(Trim(B));
  Result := CompareText(RemoveBackslashUnlessRoot(A), RemoveBackslashUnlessRoot(B)) = 0;
end;

function ScanPath(Value, Target: String; var Remaining: String): Boolean;
var
  I: Integer;
  Entry, Separator: String;
begin
  Result := False;
  Remaining := '';
  Separator := '';
  repeat
    I := Pos(';', Value);
    if I = 0 then Entry := Value else Entry := Copy(Value, 1, I - 1);
    if (not Result) and SamePath(Entry, Target) then
      Result := True
    else begin
      Remaining := Remaining + Separator + Entry;
      Separator := ';';
    end;
    if I <> 0 then Delete(Value, 1, I);
  until I = 0;
end;

procedure UpdatePath(Enable: Boolean);
var
  Owned, Target, Value, Remaining: String;
begin
  Target := ExpandConstant('{app}');
  Value := '';
  RegQueryStringValue(HKCU, EnvKey, 'Path', Value);
  if RegQueryStringValue(HKCU, StateKey, PathOwner, Owned) and (Owned <> '') and
     ((not Enable) or (not SamePath(Owned, Target))) then begin
    if ScanPath(Value, Owned, Remaining) then begin
      if not RegWriteExpandStringValue(HKCU, EnvKey, 'Path', Remaining) then
        RaiseException('Could not clean up the FlashPeek entry in PATH.');
      Value := Remaining;
    end;
    RegDeleteValue(HKCU, StateKey, PathOwner);
  end;
  if Enable and (not ScanPath(Value, Target, Remaining)) then begin
    if Value <> '' then Value := Value + ';';
    if not RegWriteStringValue(HKCU, StateKey, PathOwner, Target) then
      RaiseException('Could not record the FlashPeek entry in PATH.');
    if not RegWriteExpandStringValue(HKCU, EnvKey, 'Path', Value + Target) then begin
      RegDeleteValue(HKCU, StateKey, PathOwner);
      RaiseException('Could not add FlashPeek to PATH.');
    end;
  end;
end;

function StopHotkey(): Boolean;
var
  Exe: String;
  Code: Integer;
begin
  Exe := ExpandConstant('{app}\FlashPeekHotkey.exe');
  Result := (not FileExists(Exe)) or
    (Exec(Exe, '--stop', '', SW_HIDE, ewWaitUntilTerminated, Code) and (Code = 0));
end;

procedure UpdateHotkey(Enable: Boolean);
var
  Command, Previous: String;
begin
  Command := '"' + ExpandConstant('{app}\FlashPeekHotkey.exe') + '"';
  if Enable then begin
    if not RegWriteStringValue(HKCU, RunKey, HotkeyName, Command) then
      RaiseException('Could not register the FlashPeek keyboard shortcut at sign-in.');
  end else if RegQueryStringValue(HKCU, RunKey, HotkeyName, Previous) and
    (CompareText(Command, Previous) = 0) then RegDeleteValue(HKCU, RunKey, HotkeyName);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Target: String;
begin
  Result := '';
  Target := ExpandConstant('{app}');
  if WizardIsTaskSelected('addtopath') and ((Pos(';', Target) <> 0) or (Pos('%', Target) <> 0)) then
    Result := 'To add FlashPeek to PATH, choose a folder without semicolons or percent signs.'
  else if not StopHotkey() then
    Result := 'FlashPeek could not stop its keyboard listener. Close FlashPeek and try again.'
  else
    DarkIcon := IsSystemDarkTheme();
end;

procedure CurStepChanged(Step: TSetupStep);
begin
  if Step = ssPostInstall then begin
    UpdatePath(WizardIsTaskSelected('addtopath'));
    UpdateHotkey(WizardIsTaskSelected('hotkey'));
  end;
end;

function InitializeUninstall(): Boolean;
begin
  Result := StopHotkey();
  if not Result then Log('FlashPeek could not stop its keyboard listener.');
end;

procedure CurUninstallStepChanged(Step: TUninstallStep);
begin
  if Step = usUninstall then begin
    UpdateHotkey(False);
    UpdatePath(False);
  end;
end;
