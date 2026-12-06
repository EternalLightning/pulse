{ SPDX-License-Identifier: Apache-2.0 }

const
  RmMoreData = 234;
  RmFailShutdown = 351;
  BridgeCloseGraceMs = 4000;
  BridgeRecheckMs = 200;
  QsAllInput = $04FF;
  MwmoInputAvailable = 4;
  BridgeButtonClick = $00F5;

var
  BridgeCloseRescanPending: Boolean;

{ Inno Setup 6 runs this script in a 32-bit process. The pointer arguments
  other than the file list and session key are always null. }
function RmStartSession(var Session: DWORD; Flags: DWORD; Key: String): DWORD;
  external 'RmStartSession@{sys}\rstrtmgr.dll stdcall delayload setuponly';
function RmRegisterResources(Session, FileCount: DWORD; Files: TArrayOfString;
  AppCount, Apps, ServiceCount, Services: DWORD): DWORD;
  external 'RmRegisterResources@{sys}\rstrtmgr.dll stdcall delayload setuponly';
function RmGetList(Session: DWORD; var Needed, Count: DWORD; Apps: DWORD;
  var RebootReasons: DWORD): DWORD;
  external 'RmGetList@{sys}\rstrtmgr.dll stdcall delayload setuponly';
function RmShutdown(Session, Flags, Callback: DWORD): DWORD;
  external 'RmShutdown@{sys}\rstrtmgr.dll stdcall delayload setuponly';
function RmEndSession(Session: DWORD): DWORD;
  external 'RmEndSession@{sys}\rstrtmgr.dll stdcall delayload setuponly';
function BridgeCloseTick: Int64;
  external 'GetTickCount64@{sys}\kernel32.dll stdcall setuponly';
function WaitForBridgeMessages(Count, Handles, Milliseconds, WakeMask, Flags: DWORD): DWORD;
  external 'MsgWaitForMultipleObjectsEx@{sys}\user32.dll stdcall setuponly';
function PostBridgeButtonClick(Window: HWND; Message, WParam, LParam: DWORD): Boolean;
  external 'PostMessageW@{sys}\user32.dll stdcall setuponly';

function OpenBridgeCloseSession(const FileName: String; var Session: DWORD): Boolean;
var
  Key: String;
  Files: TArrayOfString;
  Code: DWORD;
begin
  Key := StringOfChar(#0, 33);
  SetArrayLength(Files, 1);
  Files[0] := FileName;
  Code := RmStartSession(Session, 0, Key);
  Result := False;
  if Code <> 0 then
  begin
    Log('Could not start Restart Manager for the file dialog bridge: ' + IntToStr(Code) + '.');
    Exit;
  end;
  try
    Code := RmRegisterResources(Session, 1, Files, 0, 0, 0, 0);
    Result := Code = 0;
    if not Result then
      Log('Could not register the file dialog bridge with Restart Manager: ' + IntToStr(Code) + '.');
  finally
    if not Result then RmEndSession(Session);
  end;
end;

function QueryBridgeCloseSession(Session: DWORD; var InUse: Boolean): Boolean;
var
  Needed, Count, RebootReasons, Code: DWORD;
begin
  Count := 0;
  Needed := 0;
  RebootReasons := 0;
  Code := RmGetList(Session, Needed, Count, 0, RebootReasons);
  Result := ((Code = 0) or (Code = RmMoreData)) and (RebootReasons = 0);
  InUse := (Code = RmMoreData) or (Needed <> 0);
end;

function WaitForBridgeRelease(const FileName: String; Page: TOutputMarqueeProgressWizardPage): Boolean;
var
  Deadline, NextCheck, Now: Int64;
  Session: DWORD;
  InUse, Checked: Boolean;
begin
  Result := False;
  Deadline := BridgeCloseTick + BridgeCloseGraceMs;
  repeat
    { The shutdown session can retain stale owners after the DLL is unloaded. }
    if not OpenBridgeCloseSession(FileName, Session) then Exit;
    try
      Checked := QueryBridgeCloseSession(Session, InUse);
    finally
      RmEndSession(Session);
    end;
    if not Checked then Exit;
    if not InUse then
    begin
      Log('The file dialog bridge was released after the shutdown request.');
      Result := True;
      Exit;
    end;
    Now := BridgeCloseTick;
    if Now >= Deadline then
    begin
      Log('The file dialog bridge is still in use after waiting.');
      Exit;
    end;
    NextCheck := Now + BridgeRecheckMs;
    if NextCheck > Deadline then NextCheck := Deadline;
    repeat
      Page.Animate;
      Now := BridgeCloseTick;
      if Now >= NextCheck then Break;
      if WaitForBridgeMessages(0, 0, DWORD(NextCheck - Now), QsAllInput, MwmoInputAvailable) <> 0 then Break;
    until False;
  until False;
end;

function ClosePulseBridgeHosts(const FileName: String): Boolean;
var
  Session, Code: DWORD;
  Page: TOutputMarqueeProgressWizardPage;
  InUse: Boolean;
begin
  Result := False;
  if not FileExists(FileName) then Exit;
  if not OpenBridgeCloseSession(FileName, Session) then Exit;
  Page := nil;
  try
    try
      if not QueryBridgeCloseSession(Session, InUse) or not InUse then Exit;
      Page := CreateOutputMarqueeProgressPage(SetupMessage(msgWizardPreparing),
        SetupMessage(msgStatusClosingApplications));
      Page.Show;
      Code := RmShutdown(Session, 0, 0);
      Log('File dialog bridge shutdown returned ' + IntToStr(Code) + '.');
    finally
      RmEndSession(Session);
    end;
    if Code = RmFailShutdown then Result := WaitForBridgeRelease(FileName, Page);
  finally
    if Page <> nil then
    begin
      Page.Hide;
      Page.Free;
    end;
  end;
end;

function NextButtonClick(CurPageID: Integer): Boolean;
begin
  Result := True;
  if (CurPageID <> wpPreparing) or WizardSilent then Exit;
  if not WizardForm.PreparingMemo.Visible or not WizardForm.PreparingYesRadio.Checked then Exit;
  { Consent comes from the native page. Inno still handles any remaining locks. }
  try
    if ClosePulseBridgeHosts(ExpandConstant('{app}\{#BridgeFileName}')) and WizardForm.BackButton.Visible then
    begin
      { Revisiting Preparing makes Inno discard its original Restart Manager session. }
      if not PostBridgeButtonClick(WizardForm.BackButton.Handle, BridgeButtonClick, 0, 0) then Exit;
      BridgeCloseRescanPending := True;
      Result := False;
      Log('Rechecking the installation files in the native installer.');
      PostBridgeButtonClick(WizardForm.NextButton.Handle, BridgeButtonClick, 0, 0);
    end;
  except
    Log('File dialog bridge shutdown check failed: ' + GetExceptionMessage);
  end;
end;
