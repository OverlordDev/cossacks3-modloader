@name host: login on the server hosted in this game
@server 31523 open
@connect 127.0.0.1:31523
@wait 1
LanShutdown;
LanSetMyEmail('host@example.com');
LanSetMyPassword('hostpass1');
LanSetMyCDKey('HostPlayer');
gint_gui_connectserverstate := 2;
LanPublicServerEnter('127.0.0.1', 31523);
@until 40 LanMyInfoID > 0
@value LanMyInfoName
@value IntToStr(LanMyInfoID)
@wait 2

@name host: create the room (what the "Create" button of the dialog does, without the text box)
_map_ResetMapSettings(gMap, False, not gInternetShell.bratingroom, False, gInternetShell.bratingroom, False, False);
gMap.bbattle := gInternetShell.bhistoricalbattle;
var checksum : String;
if gbool_modsscript then
checksum := gstring_checksum
else
checksum := '0' + gstring_checksum;
LanCreateGame('', #34 + 'E2E match' + #34 + #9 + #34 + #34 + #9 + checksum, '0', gc_MaxPlayerCount - 1);
LanClSetMyTeam(gc_MaxPlayerCount + 1);
LanPublicServerUpdateClientInfo(LanMyInfoID);
LanPublicServerUpdateInfo;
@until 20 gInternetShell.currentsessionid > 0
@value IntToStr(gInternetShell.currentsessionid)
@wait 2
@shot host_room

@name host: wait for the other player to join the room
@until 120 LanGetClientsCount >= 2
@value IntToStr(LanGetClientsCount)
@wait 3
@shot host_joined

@name host: wait until the player is ready (gc_LAN_ROOM_READY) and start the game
@wait 8
@value IntToStr(gMap.players[0].lanid) + ' ' + IntToStr(gMap.players[1].lanid)
@shot host_before_start
@stats
_gui_SendTagToState('EventCustomGame', 103);
@wait 70
@shot host_started
@stats
@name probe: map and generation settings
@value IntToStr(GetMapWidth) + 'x' + IntToStr(GetMapHeight) + ' nextuid=' + IntToStr(GetMapNextUniqId)
@value 'gen: size=' + IntToStr(gMap.settings.gen.mapsize) + ' terrain=' + IntToStr(gMap.settings.gen.terraintype) + ' relief=' + IntToStr(gMap.settings.gen.relieftype) + ' season=' + IntToStr(gMap.settings.gen.season) + ' res=' + IntToStr(gMap.settings.gen.resourcestart) + ' mines=' + IntToStr(gMap.settings.gen.resourcemines) + ' rk0=' + IntToStr(gMap.settings.gen.randkey0) + ' rk1=' + IntToStr(gMap.settings.gen.randkey1)
@value 'players: ' + IntToStr(gMap.players[0].lanid) + '/' + IntToStr(gMap.players[0].cid) + '/' + IntToStr(gMap.players[0].team) + ' ' + IntToStr(gMap.players[1].lanid) + '/' + IntToStr(gMap.players[1].cid) + '/' + IntToStr(gMap.players[1].team)
@value 'lanmode=' + IntToStr(GetLanMode) + ' ready=' + BoolToStr(IsLanReady) + ' clients=' + IntToStr(LanGetClientsCount)
@value 'gamemode=' + IntToStr(gInterface.gamemode) + ' gamestage=' + IntToStr(gMap.gamestage) + ' readysent=' + BoolToStr(gbool_gui_onlinedoreadysent) + ' progstart=' + FloatToStr(gfloat_gui_onlinedoprogressstart) + ' now=' + FloatToStr(_misc_GetRealTime) + ' online=' + BoolToStr(_net_IsOnline) + ' server=' + BoolToStr(_net_IsServer) + ' client=' + BoolToStr(_net_IsClient)
@value 'pause=' + BoolToStr(GetProgressingPauseMode) + ' recreate=' + BoolToStr(gLanRecreate.brecreatestarted) + ' lanready=' + BoolToStr(IsLanReady) + ' progresstick=' + IntToStr(gint_gui_progresstick) + ' loaded0=' + BoolToStr(gMap.players[0].bloaded) + ' loaded1=' + BoolToStr(gMap.players[1].bloaded)
@try 20 gMap.gamestage = 2
@stats
@value IntToStr(gMap.gamestage)

@name match: wait for the client to give an order, then compare the world
@wait 12
@name SAMPLE
var s : String = '';
var p : Integer;
for p := 0 to 1 do
begin
   var plHnd : Integer = GetPlayerHandleByIndex(p);
   var n : Integer = GetPlayerGameObjectsCountByHandle(plHnd);
   var sx, sz : Float;
   var i : Integer;
   for i := 0 to n - 1 do
   begin
      var h : Integer = GetGameObjectHandleByIndex(i, plHnd);
      sx := sx + GetGameObjectPositionXByHandle(h);
      sz := sz + GetGameObjectPositionZByHandle(h);
   end;
   s := s + ' p' + IntToStr(p) + ':n=' + IntToStr(n) + ',sx=' + FloatToStr(sx) + ',sz=' + FloatToStr(sz);
end;
ML_RET('T=' + FloatToStr(GetGameTime) + s);
@wait 5
@name SAMPLE
var s : String = '';
var p : Integer;
for p := 0 to 1 do
begin
   var plHnd : Integer = GetPlayerHandleByIndex(p);
   var n : Integer = GetPlayerGameObjectsCountByHandle(plHnd);
   var sx, sz : Float;
   var i : Integer;
   for i := 0 to n - 1 do
   begin
      var h : Integer = GetGameObjectHandleByIndex(i, plHnd);
      sx := sx + GetGameObjectPositionXByHandle(h);
      sz := sz + GetGameObjectPositionZByHandle(h);
   end;
   s := s + ' p' + IntToStr(p) + ':n=' + IntToStr(n) + ',sx=' + FloatToStr(sx) + ',sz=' + FloatToStr(sz);
end;
ML_RET('T=' + FloatToStr(GetGameTime) + s);
@wait 5
@name SAMPLE
var s : String = '';
var p : Integer;
for p := 0 to 1 do
begin
   var plHnd : Integer = GetPlayerHandleByIndex(p);
   var n : Integer = GetPlayerGameObjectsCountByHandle(plHnd);
   var sx, sz : Float;
   var i : Integer;
   for i := 0 to n - 1 do
   begin
      var h : Integer = GetGameObjectHandleByIndex(i, plHnd);
      sx := sx + GetGameObjectPositionXByHandle(h);
      sz := sz + GetGameObjectPositionZByHandle(h);
   end;
   s := s + ' p' + IntToStr(p) + ':n=' + IntToStr(n) + ',sx=' + FloatToStr(sx) + ',sz=' + FloatToStr(sz);
end;
ML_RET('T=' + FloatToStr(GetGameTime) + s);
@wait 5
@name SAMPLE
var s : String = '';
var p : Integer;
for p := 0 to 1 do
begin
   var plHnd : Integer = GetPlayerHandleByIndex(p);
   var n : Integer = GetPlayerGameObjectsCountByHandle(plHnd);
   var sx, sz : Float;
   var i : Integer;
   for i := 0 to n - 1 do
   begin
      var h : Integer = GetGameObjectHandleByIndex(i, plHnd);
      sx := sx + GetGameObjectPositionXByHandle(h);
      sz := sz + GetGameObjectPositionZByHandle(h);
   end;
   s := s + ' p' + IntToStr(p) + ':n=' + IntToStr(n) + ',sx=' + FloatToStr(sx) + ',sz=' + FloatToStr(sz);
end;
ML_RET('T=' + FloatToStr(GetGameTime) + s);
@wait 5
@name SAMPLE
var s : String = '';
var p : Integer;
for p := 0 to 1 do
begin
   var plHnd : Integer = GetPlayerHandleByIndex(p);
   var n : Integer = GetPlayerGameObjectsCountByHandle(plHnd);
   var sx, sz : Float;
   var i : Integer;
   for i := 0 to n - 1 do
   begin
      var h : Integer = GetGameObjectHandleByIndex(i, plHnd);
      sx := sx + GetGameObjectPositionXByHandle(h);
      sz := sz + GetGameObjectPositionZByHandle(h);
   end;
   s := s + ' p' + IntToStr(p) + ':n=' + IntToStr(n) + ',sx=' + FloatToStr(sx) + ',sz=' + FloatToStr(sz);
end;
ML_RET('T=' + FloatToStr(GetGameTime) + s);
@wait 5
@name SAMPLE
var s : String = '';
var p : Integer;
for p := 0 to 1 do
begin
   var plHnd : Integer = GetPlayerHandleByIndex(p);
   var n : Integer = GetPlayerGameObjectsCountByHandle(plHnd);
   var sx, sz : Float;
   var i : Integer;
   for i := 0 to n - 1 do
   begin
      var h : Integer = GetGameObjectHandleByIndex(i, plHnd);
      sx := sx + GetGameObjectPositionXByHandle(h);
      sz := sz + GetGameObjectPositionZByHandle(h);
   end;
   s := s + ' p' + IntToStr(p) + ':n=' + IntToStr(n) + ',sx=' + FloatToStr(sx) + ',sz=' + FloatToStr(sz);
end;
ML_RET('T=' + FloatToStr(GetGameTime) + s);
@wait 5
@name SAMPLE
var s : String = '';
var p : Integer;
for p := 0 to 1 do
begin
   var plHnd : Integer = GetPlayerHandleByIndex(p);
   var n : Integer = GetPlayerGameObjectsCountByHandle(plHnd);
   var sx, sz : Float;
   var i : Integer;
   for i := 0 to n - 1 do
   begin
      var h : Integer = GetGameObjectHandleByIndex(i, plHnd);
      sx := sx + GetGameObjectPositionXByHandle(h);
      sz := sz + GetGameObjectPositionZByHandle(h);
   end;
   s := s + ' p' + IntToStr(p) + ':n=' + IntToStr(n) + ',sx=' + FloatToStr(sx) + ',sz=' + FloatToStr(sz);
end;
ML_RET('T=' + FloatToStr(GetGameTime) + s);
@wait 5
@name SAMPLE
var s : String = '';
var p : Integer;
for p := 0 to 1 do
begin
   var plHnd : Integer = GetPlayerHandleByIndex(p);
   var n : Integer = GetPlayerGameObjectsCountByHandle(plHnd);
   var sx, sz : Float;
   var i : Integer;
   for i := 0 to n - 1 do
   begin
      var h : Integer = GetGameObjectHandleByIndex(i, plHnd);
      sx := sx + GetGameObjectPositionXByHandle(h);
      sz := sz + GetGameObjectPositionZByHandle(h);
   end;
   s := s + ' p' + IntToStr(p) + ':n=' + IntToStr(n) + ',sx=' + FloatToStr(sx) + ',sz=' + FloatToStr(sz);
end;
ML_RET('T=' + FloatToStr(GetGameTime) + s);
@wait 5
@name SAMPLE
var s : String = '';
var p : Integer;
for p := 0 to 1 do
begin
   var plHnd : Integer = GetPlayerHandleByIndex(p);
   var n : Integer = GetPlayerGameObjectsCountByHandle(plHnd);
   var sx, sz : Float;
   var i : Integer;
   for i := 0 to n - 1 do
   begin
      var h : Integer = GetGameObjectHandleByIndex(i, plHnd);
      sx := sx + GetGameObjectPositionXByHandle(h);
      sz := sz + GetGameObjectPositionZByHandle(h);
   end;
   s := s + ' p' + IntToStr(p) + ':n=' + IntToStr(n) + ',sx=' + FloatToStr(sx) + ',sz=' + FloatToStr(sz);
end;
ML_RET('T=' + FloatToStr(GetGameTime) + s);
@wait 5
@name SAMPLE
var s : String = '';
var p : Integer;
for p := 0 to 1 do
begin
   var plHnd : Integer = GetPlayerHandleByIndex(p);
   var n : Integer = GetPlayerGameObjectsCountByHandle(plHnd);
   var sx, sz : Float;
   var i : Integer;
   for i := 0 to n - 1 do
   begin
      var h : Integer = GetGameObjectHandleByIndex(i, plHnd);
      sx := sx + GetGameObjectPositionXByHandle(h);
      sz := sz + GetGameObjectPositionZByHandle(h);
   end;
   s := s + ' p' + IntToStr(p) + ':n=' + IntToStr(n) + ',sx=' + FloatToStr(sx) + ',sz=' + FloatToStr(sz);
end;
ML_RET('T=' + FloatToStr(GetGameTime) + s);
@wait 5
@name SAMPLE
var s : String = '';
var p : Integer;
for p := 0 to 1 do
begin
   var plHnd : Integer = GetPlayerHandleByIndex(p);
   var n : Integer = GetPlayerGameObjectsCountByHandle(plHnd);
   var sx, sz : Float;
   var i : Integer;
   for i := 0 to n - 1 do
   begin
      var h : Integer = GetGameObjectHandleByIndex(i, plHnd);
      sx := sx + GetGameObjectPositionXByHandle(h);
      sz := sz + GetGameObjectPositionZByHandle(h);
   end;
   s := s + ' p' + IntToStr(p) + ':n=' + IntToStr(n) + ',sx=' + FloatToStr(sx) + ',sz=' + FloatToStr(sz);
end;
ML_RET('T=' + FloatToStr(GetGameTime) + s);
@wait 5
@name SAMPLE
var s : String = '';
var p : Integer;
for p := 0 to 1 do
begin
   var plHnd : Integer = GetPlayerHandleByIndex(p);
   var n : Integer = GetPlayerGameObjectsCountByHandle(plHnd);
   var sx, sz : Float;
   var i : Integer;
   for i := 0 to n - 1 do
   begin
      var h : Integer = GetGameObjectHandleByIndex(i, plHnd);
      sx := sx + GetGameObjectPositionXByHandle(h);
      sz := sz + GetGameObjectPositionZByHandle(h);
   end;
   s := s + ' p' + IntToStr(p) + ':n=' + IntToStr(n) + ',sx=' + FloatToStr(sx) + ',sz=' + FloatToStr(sz);
end;
ML_RET('T=' + FloatToStr(GetGameTime) + s);
@stats

@name host: leave the match (EventMenu: exit to main menu, approved)
@value 'host leaves at T=' + FloatToStr(GetGameTime)
_gui_SendTagToState('EventMenu', 106);
@wait 6
@value 'after leaving: lanmode=' + IntToStr(GetLanMode) + ' online=' + BoolToStr(_net_IsOnline) + ' gamemode=' + IntToStr(gInterface.gamemode)
@stats
@wait 10
@end
