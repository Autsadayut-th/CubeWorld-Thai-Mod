[Setup]
AppId=CubeWorldThai121
AppName=Cube World Thai
AppVersion=1.2.1
VersionInfoVersion=1.2.1.0
DefaultDirName={code:SteamDir}
UsePreviousAppDir=no
DisableDirPage=no
DisableProgramGroupPage=yes
DirExistsWarning=no
AppendDefaultDirName=no
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
WizardStyle=modern
OutputDir=Release
OutputBaseFilename=CubeWorld-Thai-Setup-v1.2.1
InfoBeforeFile=notice.txt
UninstallFilesDir={app}\ThaiMod-1.2.1
CreateUninstallRegKey=no
CloseApplications=no
RestartApplications=no
SetupLogging=yes
Compression=lzma
[LangOptions]
LanguageName=ไทย
LanguageID=$041E
DialogFontName=Tahoma
[Messages]
SetupWindowTitle=ติดตั้ง %1
ButtonBack=ย้อนกลับ
ButtonNext=ถัดไป
ButtonInstall=ติดตั้ง
ButtonCancel=ยกเลิก
ButtonFinish=เสร็จสิ้น
ButtonBrowse=เลือก...
WizardInfoBefore=ก่อนติดตั้งภาษาไทย
InfoBeforeLabel=อ่านข้อมูลความปลอดภัยและการสำรองไฟล์ก่อนดำเนินการ
InfoBeforeClickLabel=กดถัดไปเพื่อเลือกโฟลเดอร์เกม
WizardSelectDir=เลือกโฟลเดอร์ Cube World
SelectDirDesc=เลือกโฟลเดอร์เกมที่มี cubeworld.exe
SelectDirLabel3=โฟลเดอร์เกมสำหรับ [name]
SelectDirBrowseLabel=ตรวจสอบตำแหน่งจาก Steam > Manage > Browse local files แล้วกดถัดไป
WizardReady=พร้อมติดตั้ง
ReadyLabel1=พร้อมติดตั้ง [name] ลงในโฟลเดอร์เกม
ReadyLabel2b=กดติดตั้งเพื่อดำเนินการ
ReadyMemoDir=โฟลเดอร์เกม
WizardInstalling=กำลังติดตั้ง
InstallingLabel=กรุณารอขณะติดตั้ง [name]
FinishedHeadingLabel=ติดตั้ง [name] เรียบร้อย
FinishedLabelNoIcons=เปิด Cube World ผ่าน Steam เลือก Yes หากถามว่าจะโหลดม็อดหรือไม่ แล้วใช้ภาษา English ในเกม%n%nถอนการติดตั้งด้วย ThaiMod-1.2.1\unins000.exe ในโฟลเดอร์เกม
ClickFinish=กดเสร็จสิ้นเพื่อปิด
ConfirmUninstall=ปิดเกมก่อน ต้องการถอน %1 และคืนไฟล์ที่สำรองไว้หรือไม่
UninstalledAll=ถอน %1 เรียบร้อยแล้ว
[Files]
Source: "Payload\dict_en.xml"; DestDir: "{app}"; Flags: ignoreversion
Source: "Payload\dict_en.xml"; DestDir: "{app}\Mods\CubeWorldRetouch"; Flags: ignoreversion; Check: IsRetouch
Source: "Payload\resource1.dat"; DestDir: "{app}"; Flags: ignoreversion
Source: "Payload\resource2.dat"; DestDir: "{app}"; Flags: ignoreversion
Source: "Payload\CubeModLoader.fip"; DestDir: "{app}"; Flags: ignoreversion; Check: NeedLoader
Source: "Payload\ThaiMod.dll"; DestDir: "{app}\Mods"; Flags: ignoreversion
Source: "Payload\font.ttf"; DestDir: "{app}\Mods\ThaiMod"; Flags: ignoreversion
Source: "Payload\ui_th.txt"; DestDir: "{app}\Mods\ThaiMod"; Flags: ignoreversion
Source: "Payload\retouch_th.txt"; DestDir: "{app}\Mods\ThaiMod"; Flags: ignoreversion
Source: "Payload\OFL-ChakraPetch.txt"; DestDir: "{app}\Mods\ThaiMod"; Flags: ignoreversion
[Code]
function SteamDir(Param: String): String;
var S, F, L: String; Lines: TArrayOfString; I, J: Integer;
begin
  if not RegQueryStringValue(HKCU,'Software\Valve\Steam','SteamPath',S) then
    S := ExpandConstant('{commonpf32}\Steam');
  StringChangeEx(S,'/','\',True);
  F := '\steamapps\common\Cube World';
  Result := S+F;
  if FileExists(Result+'\cubeworld.exe') then exit;
  if LoadStringsFromFile(S+'\steamapps\libraryfolders.vdf',Lines) then
    for I:=0 to GetArrayLength(Lines)-1 do begin
      L:=Trim(Lines[I]);
      if Pos('"path"',L)=1 then begin
        Delete(L,1,6); L:=Trim(L);
        J:=Length(L);
        if J>2 then begin
          L:=Copy(L,2,J-2); StringChangeEx(L,'\\','\',True);
          if FileExists(L+F+'\cubeworld.exe') then begin Result:=L+F; exit; end;
        end;
      end;
    end;
end;
function Root: String;
begin Result:=ExpandConstant('{app}\'); end;
function IsRetouch: Boolean;
begin Result:=FileExists(Root+'CubeWorldRetouch.fip'); end;
function NeedLoader: Boolean;
begin Result:=(not IsRetouch) and (not FileExists(Root+'CubeModLoader.fip')); end;
function UpdateReadyMemo(Space,NewLine,UserInfo,DirInfo,TypeInfo,ComponentsInfo,GroupInfo,TasksInfo:String): String;
begin
  Result:=DirInfo+NewLine+NewLine;
  if IsRetouch then Result:=Result+'Retouch • ใช้ตัวโหลดของ Retouch'
  else if NeedLoader then Result:=Result+'Vanilla • เพิ่ม CubeModLoader 7.3'
  else Result:=Result+'Vanilla • ใช้ CubeModLoader ที่มีอยู่';
end;
function Backup: String;
begin Result:=Root+'ThaiBackup\Full121\'; end;
function Managed(I: Integer): String;
begin
 case I of
  0: Result:='dict_en.xml';
  1: Result:='resource1.dat';
  2: Result:='resource2.dat';
  3: Result:='Mods\ThaiMod.dll';
  4: Result:='Mods\ThaiMod\font.ttf';
  5: Result:='Mods\ThaiMod\ui_th.txt';
  6: Result:='Mods\ThaiMod\retouch_th.txt';
  7: Result:='Mods\ThaiMod\OFL-ChakraPetch.txt';
  8: Result:='mods-settings.cwb';
  9: Result:='Mods\CubeWorldRetouch\dict_en.xml';
 end;
end;
var NewSettings: AnsiString;
function PrepareToInstall(var NeedsRestart: Boolean): String;
var I, Last: Integer; N, S: String;  Lines:TArrayOfString; Found:Boolean;
begin
 Result:='เลือกโฟลเดอร์เกมที่มี cubeworld.exe และปิดเกมก่อนติดตั้ง';
 if not FileExists(Root+'cubeworld.exe') or (FindWindowByWindowName('Cube World')<>0) then exit;
 if DirExists(Root+'ThaiMod-1.2.0') then begin Result:='กรุณาถอนรุ่นเดิมผ่าน ThaiMod-1.2.0\unins000.exe ก่อน';exit;end;
 if DirExists(Root+'ThaiMod-1.2.1') then begin Result:='กรุณาถอนรุ่นเดิมผ่าน ThaiMod-1.2.1\unins000.exe ก่อน';exit;end;
 if IsRetouch and FileExists(Root+'CubeModLoader.fip') then begin Result:='พบตัวโหลดสองตัว กรุณาย้าย CubeModLoader.fip ออกก่อนใช้ Retouch';exit;end;
 Result:='พบสำเนาเดิมใน ThaiBackup\Full121 โปรดย้ายสำเนาไปเก็บไว้ก่อน';
 if DirExists(Backup) then exit;
 Result:='อ่าน mods-settings.cwb ไม่ได้';
 Found:=False; NewSettings:='';
 if FileExists(Root+Managed(8)) then begin
   if not LoadStringsFromFile(Root+Managed(8),Lines) then exit;
   for I:=0 to GetArrayLength(Lines)-1 do begin
     S:=Lowercase(Trim(Lines[I])); StringChangeEx(S,'/','\',True);
     if Pos('mods\thaimod.dll:',S)=1 then begin Lines[I]:='Mods\ThaiMod.dll:1';Found:=True; end;
     NewSettings:=NewSettings+Utf8Encode(Lines[I])+#13#10;
   end;
 end;
 if not Found then NewSettings:=NewSettings+'Mods\ThaiMod.dll:1'+#13#10;
 Result:='สำรองไฟล์ไม่ได้ ตรวจสอบสิทธิ์เขียนโฟลเดอร์เกม';
 if not ForceDirectories(Backup) then exit;
 Last:=8; if IsRetouch then Last:=9;
 for I:=0 to Last do begin
   N:=Managed(I);
   if FileExists(Root+N) then begin
     if not ForceDirectories(ExtractFileDir(Backup+N)) or not FileCopy(Root+N,Backup+N,True) then exit;
   end;
 end;
 if not SaveStringToFile(Backup+'settings-installed.txt',NewSettings,False) then exit;
 Result:='';
end;
procedure CurStepChanged(Step:TSetupStep);
begin
 if Step=ssPostInstall then
   if not SaveStringToFile(Root+Managed(8),NewSettings,False) then RaiseException('บันทึกการตั้งค่าม็อดไม่ได้');
end;
function InitializeUninstall(): Boolean;
begin if FindWindowByWindowName('Cube World')<>0 then begin Result:=False;MsgBox('ปิดเกมก่อนถอน',mbError,MB_OK);exit;end; Result:=FileExists(Backup+'settings-installed.txt');if not Result then MsgBox('ไม่พบไฟล์สำรอง ThaiBackup\Full121',mbError,MB_OK); end;
procedure CurUninstallStepChanged(Step:TUninstallStep);
var I:Integer; N:String; Failed:Boolean;
begin
 if Step<>usPostUninstall then exit;
 Failed:=False;
 for I:=0 to 9 do begin
   N:=Managed(I);
   if I=8 then begin
     if FileExists(Root+N) then begin
       if GetSHA256OfFile(Root+N)<>GetSHA256OfFile(Backup+'settings-installed.txt') then continue;
       if not FileExists(Backup+N) then DeleteFile(Root+N);
     end;
   end;
   if FileExists(Backup+N) then begin
     ForceDirectories(ExtractFileDir(Root+N));
     if not FileCopy(Backup+N,Root+N,False) then Failed:=True;
   end;
 end;
 if Failed then MsgBox('คืนไฟล์ไม่ครบ โปรดตรวจ ThaiBackup\Full121',mbError,MB_OK)
 else if not RenameFile(RemoveBackslashUnlessRoot(Backup),Root+'ThaiBackup\Full121-'+GetDateTimeString('yyyymmdd-hhnnss','-',':')) then Log('Backup retained');
end;

