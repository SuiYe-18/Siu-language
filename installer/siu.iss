; Inno Setup script for Siu 0.2.1 (Windows x64)
; Build: "D:\Inno Setup 6\ISCC.exe" installer\siu.iss

[Setup]
AppId={{6D3E1B2A-8C4F-4A57-9B60-3E2D7C1F5A84}
AppName=Siu
AppVersion=0.2.1
AppVerName=Siu 0.2.1
AppPublisher=Siu
DefaultDirName={localappdata}\Siu
DefaultGroupName=Siu
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
OutputDir=..\dists
OutputBaseFilename=Siu-0.2.1-win64-setup
UninstallDisplayIcon={app}\siu.exe
LicenseFile=..\COPYING
InfoBeforeFile=README.txt

[Tasks]
Name: "modifypath"; Description: "Add Siu to PATH (current user)"; GroupDescription: "Environment:"; Flags: checkedonce

[Files]
Source: "..\bin\siu.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\bin\run-time\exepc_runtime.bin"; DestDir: "{app}\run-time"; Flags: ignoreversion
Source: "..\COPYING"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\COPYING.LESSER"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\COPYING.RUNTIME"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\LICENSE"; DestDir: "{app}"; Flags: ignoreversion
Source: "README.txt"; DestDir: "{app}"; DestName: "README-installer.txt"; Flags: ignoreversion

[Run]
Filename: "{app}\siu.exe"; Parameters: "--version"; Description: "Check the installed compiler"; Flags: postinstall nowait skipifsilent unchecked

[Code]
const
  EnvKey = 'Environment';

function TrimTrailingSemi(P: string): string;
begin
  Result := P;
  while (Length(Result) > 0) and (Result[Length(Result)] = ';') do
    Delete(Result, Length(Result), 1);
end;

function PathHasEntry(const PathValue, Entry: string): Boolean;
var
  Rest, Item: string;
  Semi: Integer;
begin
  Result := False;
  Rest := PathValue;
  while Rest <> '' do
  begin
    Semi := Pos(';', Rest);
    if Semi = 0 then
    begin
      Item := Rest;
      Rest := '';
    end
    else
    begin
      Item := Copy(Rest, 1, Semi - 1);
      Delete(Rest, 1, Semi);
    end;
    if CompareText(Item, Entry) = 0 then
    begin
      Result := True;
      Exit;
    end;
  end;
end;

procedure AddToUserPath(const Entry: string);
var
  Current, Updated: string;
begin
  if not RegQueryStringValue(HKCU, EnvKey, 'Path', Current) then
    Current := '';
  if PathHasEntry(Current, Entry) then
    Exit;
  Current := TrimTrailingSemi(Current);
  if Current = '' then
    Updated := Entry
  else
    Updated := Current + ';' + Entry;
  RegWriteExpandStringValue(HKCU, EnvKey, 'Path', Updated);
end;

procedure RemoveFromUserPath(const Entry: string);
var
  Current, Rest, Item, Updated: string;
  Semi: Integer;
  Found: Boolean;
begin
  if not RegQueryStringValue(HKCU, EnvKey, 'Path', Current) then
    Exit;
  Found := False;
  Updated := '';
  Rest := Current;
  while Rest <> '' do
  begin
    Semi := Pos(';', Rest);
    if Semi = 0 then
    begin
      Item := Rest;
      Rest := '';
    end
    else
    begin
      Item := Copy(Rest, 1, Semi - 1);
      Delete(Rest, 1, Semi);
    end;
    if CompareText(Item, Entry) = 0 then
      Found := True
    else if (Item <> '') or (Updated <> '') then
    begin
      if Updated = '' then
        Updated := Item
      else
        Updated := Updated + ';' + Item;
    end;
  end;
  if Found then
    RegWriteExpandStringValue(HKCU, EnvKey, 'Path', TrimTrailingSemi(Updated));
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if (CurStep = ssPostInstall) and WizardIsTaskSelected('modifypath') then
    AddToUserPath(ExpandConstant('{app}'));
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then
    RemoveFromUserPath(ExpandConstant('{app}'));
end;
