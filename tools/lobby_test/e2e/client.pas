@name client: login on the server of the host
@connect 127.0.0.1:31523
@wait 1
LanShutdown;
LanSetMyEmail('client@example.com');
LanSetMyPassword('clientpass1');
LanSetMyCDKey('ClientPlayer');
gint_gui_connectserverstate := 2;
LanPublicServerEnter('127.0.0.1', 31523);
@until 90 LanMyInfoID > 0
@value LanMyInfoName
@value IntToStr(LanMyInfoID)

@name client: wait for the room of the host
@until 120 LanPublicServerGetSessionsCount > 0
@wait 2
@shot client_list

@name client: join (what the "Join" button does)
var pSessions : Integer = _parser_ParserTemporary(True);
LanPublicServerSessionsToParser(pSessions);
var p : Integer = ParserSelectByHandleByIndex(pSessions, 0);
gInternetShell.selsessionid := ParserGetIntValueByKeyByHandle(p, 'Master');
ML_RET(IntToStr(gInternetShell.selsessionid));
@value IntToStr(gInternetShell.selsessionid)
_gui_SendTagToState('EventCreateJoinRoom', 102);
@wait 3
@value IntToStr(gInternetShell.currentsessionid)
@value IntToStr(gLanHostID)
@try 30 gLanHostID > 0
@shot client_room

@name client: ready
_gui_SendTagToState('EventCustomGame', 106);
@wait 3
@shot client_ready

@name client: wait for the game to start (NO polling while the map is generated)
@wait 70
@name probe: map and generation settings
@value IntToStr(GetMapWidth) + 'x' + IntToStr(GetMapHeight) + ' nextuid=' + IntToStr(GetMapNextUniqId)
@value 'gen: size=' + IntToStr(gMap.settings.gen.mapsize) + ' terrain=' + IntToStr(gMap.settings.gen.terraintype) + ' relief=' + IntToStr(gMap.settings.gen.relieftype) + ' season=' + IntToStr(gMap.settings.gen.season) + ' res=' + IntToStr(gMap.settings.gen.resourcestart) + ' mines=' + IntToStr(gMap.settings.gen.resourcemines) + ' rk0=' + IntToStr(gMap.settings.gen.randkey0) + ' rk1=' + IntToStr(gMap.settings.gen.randkey1)
@value 'players: ' + IntToStr(gMap.players[0].lanid) + '/' + IntToStr(gMap.players[0].cid) + '/' + IntToStr(gMap.players[0].team) + ' ' + IntToStr(gMap.players[1].lanid) + '/' + IntToStr(gMap.players[1].cid) + '/' + IntToStr(gMap.players[1].team)
@value 'lanmode=' + IntToStr(GetLanMode) + ' ready=' + BoolToStr(IsLanReady) + ' clients=' + IntToStr(LanGetClientsCount)
@value 'gamemode=' + IntToStr(gInterface.gamemode) + ' gamestage=' + IntToStr(gMap.gamestage) + ' readysent=' + BoolToStr(gbool_gui_onlinedoreadysent) + ' progstart=' + FloatToStr(gfloat_gui_onlinedoprogressstart) + ' now=' + FloatToStr(_misc_GetRealTime) + ' online=' + BoolToStr(_net_IsOnline) + ' server=' + BoolToStr(_net_IsServer) + ' client=' + BoolToStr(_net_IsClient)
@value 'pause=' + BoolToStr(GetProgressingPauseMode) + ' recreate=' + BoolToStr(gLanRecreate.brecreatestarted) + ' lanready=' + BoolToStr(IsLanReady) + ' progresstick=' + IntToStr(gint_gui_progresstick) + ' loaded0=' + BoolToStr(gMap.players[0].bloaded) + ' loaded1=' + BoolToStr(gMap.players[1].bloaded)
@try 20 gMap.gamestage = 2
@value IntToStr(gMap.gamestage)

@name match: before the order
@name PROBE-BEFORE
var s : String = '';
var p : Integer;
for p := 0 to 1 do
begin
   var plHnd : Integer = GetPlayerHandleByIndex(p);
   var n : Integer = GetPlayerGameObjectsCountByHandle(plHnd);
   var sx, sz : Float;
   var units : Integer;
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
@name client orders its first object to move
var me : Integer = GetPlayerIndexByHandle(GetPlayerHandleInterfaceIO);
var plHnd : Integer = GetPlayerHandleByIndex(me);
var n : Integer = GetPlayerGameObjectsCountByHandle(plHnd);
var grHnd : Integer = GetPlayerGrHandleByHandle(plHnd, gc_group_selected);
GroupClearGameObjectsByHandle(grHnd);
var i : Integer;
for i := 0 to n - 1 do
GroupAddGameObjectByHandle(grHnd, GetGameObjectHandleByIndex(i, plHnd));
SetGroupEnabledByHandle(grHnd, True);
var h : Integer = GetGameObjectHandleByIndex(0, plHnd);
var x : Float = GetGameObjectPositionXByHandle(h) + 6.0;
var z : Float = GetGameObjectPositionZByHandle(h) + 2.0;
_player_SetGroupPosition(plHnd, grHnd, -1, x, z, x, z, 0, -1, False, False, True, False, 0);
ML_RET('ordered: player ' + IntToStr(me) + ' group ' + IntToStr(grHnd) + ' units ' + IntToStr(GetGroupCountGameObjectsByHandle(grHnd)) + ' to ' + FloatToStr(x) + ',' + FloatToStr(z));
@wait 6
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

@name client: the host leaves now; watch what the game does
@wait 4
@value 'client after host left: T=' + FloatToStr(GetGameTime) + ' lanmode=' + IntToStr(GetLanMode) + ' online=' + BoolToStr(_net_IsOnline) + ' server=' + BoolToStr(_net_IsServer) + ' gamemode=' + IntToStr(gInterface.gamemode) + ' stage=' + IntToStr(gMap.gamestage) + ' clients=' + IntToStr(LanGetClientsCount)
@wait 8
@value 'client later: T=' + FloatToStr(GetGameTime) + ' lanmode=' + IntToStr(GetLanMode) + ' online=' + BoolToStr(_net_IsOnline) + ' server=' + BoolToStr(_net_IsServer) + ' gamemode=' + IntToStr(gInterface.gamemode) + ' stage=' + IntToStr(gMap.gamestage) + ' clients=' + IntToStr(LanGetClientsCount)
@shot client_after_host_left
@wait 8
@value 'client later2: T=' + FloatToStr(GetGameTime) + ' lanmode=' + IntToStr(GetLanMode) + ' online=' + BoolToStr(_net_IsOnline) + ' server=' + BoolToStr(_net_IsServer) + ' gamemode=' + IntToStr(gInterface.gamemode) + ' stage=' + IntToStr(gMap.gamestage) + ' clients=' + IntToStr(LanGetClientsCount)
@end
