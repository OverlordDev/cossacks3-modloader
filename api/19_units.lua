-- units — юниты: выделение, состояние, очередь приказов.
--
--   units.selected()          --> { handle, ... } — что выделил игрок (юниты и здания)
--   units.info(handle)        --> {handle, sid, player, hp, maxhp, x, z, dead, cid, id} или nil
--   units.orders(handle)      --> { {type, target, x, z}, ... } — очередь приказов, [1] — текущий
--   units.stats(handle)       --> {handle, player, cid, id, base = {{"maxhp", 200}, ...}, prop = {...}} — все статы типа объекта
--
-- type — имя из игры (_misc_GetUnitOrderTypeByIndex): move, attackobj, attackpoint, gainres, patrol,
-- guard, build, repair, gotomine, produce, performupgrade ...
--
-- СОБЫТИЯ ПРИКАЗОВ (game.on / events.on)
--   events.on("player.order", function(event, order)
--       -- order = {kind, target, x, z, group}
--       --   kind: "move" | "attack" | "attackpoint" | "guard" | "build" | "enter" | "gather" | "patrol"
--       --   target — хендл цели (attack, guard, build, enter, gather), x/z — точка (move, attackpoint,
--       --   patrol), group — хендл группы (move: событие на каждую выделенную группу)
--       return true -- приказ не отдаётся
--   end)
--
--   events.on("unit.order", function(event, handle, type, target, x, z)
--       -- ЛЮБОЙ приказ любому юниту: игрока, ИИ, из сети, из скриптов (встроено в _unit_AddOrder)
--       -- type — как в units.orders: "move", "attackobj", "gainres", "build" ...
--       return true -- приказ не добавится. Отменять — только в shared-моде одинаково на всех машинах,
--   end)           -- иначе партия разойдётся.
--
-- player.order приходит на машине игрока, который кликнул, до того как приказ ушёл в игру и в сеть:
-- кто выполняет — units.selected().

units = {}

local F, R = "\1", "\2"

local function run(code)
    if not game.exec then error("units: only server/shared scripts and pages can do this", 3) end
    return game.exec(code) or ""
end

local function split(text, sep)
    local out = {}
    if text == "" then return out end
    for piece in (text .. sep):gmatch("(.-)" .. sep) do out[#out + 1] = piece end
    return out
end

local function num(v) return tonumber((tostring(v or ""):gsub(",", "."))) or 0 end

local function checkHandle(h)
    h = math.tointeger(tonumber(h))
    if not h then error("units: handle must be a number", 3) end
    return h
end

-- units.selected(): что выделил игрок (юниты и здания). Возврат: { handle, ... } (пусто — {}).
-- Сторона: только server/shared/страница (нужен game.exec). Ошибок не кидает.
function units.selected()
    local out = {}
    for _, v in ipairs(split(run([[
var s : String;
var i : Integer;
for i := 0 to gSelectedObjects.GetCount-1 do s := s + IntToStr(gSelectedObjects.Get(i)) + #1;
ML_RET(s);]]), F)) do
        if v ~= "" then out[#out + 1] = math.tointeger(tonumber(v)) end
    end
    return out
end

-- units.info(handle): состояние объекта. Парам: handle — хендл. Возврат: { handle, sid, player, hp, maxhp, x, z, dead, cid, id } или nil (нет объекта).
-- Сторона: только server/shared/страница. Ошибки: handle не число.
function units.info(handle)
    local h = checkHandle(handle)
    local f = split(run(string.format([[
var h : Integer = %d;
var pobj : Pointer = _unit_GetTObj(h);
if pobj = nil then begin ML_RET(''); exit; end;
var cid : Integer = TObj(pobj).cid;
var id : Integer = TObj(pobj).id;
var pl : Integer = TObj(pobj).pl;
ML_RET(gObjProp[cid][id].sid + #1 + IntToStr(pl) + #1 + IntToStr(TObj(pobj).hp) + #1 +
       IntToStr(gPlayer[pl].objbase[cid][id].maxhp) + #1 + FloatToStr(GetGameObjectPositionXByHandle(h)) + #1 +
       FloatToStr(GetGameObjectPositionZByHandle(h)) + #1 + BoolToStr(TObj(pobj).bdead) + #1 + IntToStr(cid) + #1 + IntToStr(id));]], h)), F)
    if #f < 7 then return nil end
    return { handle = h, sid = f[1], player = num(f[2]), hp = num(f[3]), maxhp = num(f[4]),
             x = num(f[5]), z = num(f[6]), dead = f[7] == "True",
             cid = num(f[8]), id = num(f[9]) } -- нация и номер типа: gPlayer[player].objbase[cid][id], gObjProp[cid][id]
end

-- units.stats(handle): ВСЕ характеристики типа этого объекта — TObjBase его владельца и TObjProp — списками пар.
-- Парам: handle — хендл. Возврат: { handle, player, cid, id, base = { {"maxhp", 200}, {"price[3]", 11}, {"weapon[1].damage", 12}, ... },
-- prop = { {"vision", 900}, ... } } или nil (объекта нет). Порядок пар — как в GAME_STATE.md.
-- Зачем отдельно от state.read: инспектору нужны именно те числа, что игра держит у ЭТОГО объекта. Читается тем же способом,
-- что units.info (нация, тип и владелец берутся из самого TObj, индексы — литералами в скрипте), и режется на куски по 14
-- полей: один длинный ML_RET у игры может не поместиться. Текст кусков не зависит от хендла (хендл идёт в ML_ARG),
-- поэтому новых состояний движка на каждый объект не создаётся.
-- Сторона: только server/shared/страница. Ошибки: handle не число.
local STAT_BASE, STAT_PROP

local function statList(prefix, fields, out)
    for _, f in ipairs(fields) do
        local name, kind, lo, hi = f[1], f[2], f[3], f[4]
        if lo then
            for i = lo, hi do out[#out + 1] = { name .. "[" .. i .. "]", kind, prefix .. "." .. name .. "[" .. i .. "]" } end
        else
            out[#out + 1] = { name, kind, prefix .. "." .. name }
        end
    end
end

local function buildStatLists()
    local base, prop = {}, {}
    local B = "gPlayer[pl].objbase[cid][id]"
    statList(B, {
        { "maxhp", "i" }, { "shield", "i" }, { "buildtime", "f" }, { "speed", "f" },
        { "fishingspeed", "i" }, { "fishingmax", "i" }, { "bproduceenabled", "b" },
        { "price", "i", 0, 6 }, { "protection", "i", 0, 9 },
    }, base)
    for w = 0, 3 do
        local W = B .. ".weapon[" .. w .. "]"
        for _, f in ipairs({ { "damage", "i" }, { "damageinit", "i" }, { "damagestatic", "i" }, { "damagepercent", "i" },
                             { "radiusmax", "f" }, { "pause", "f" }, { "dispertion", "f" } }) do
            base[#base + 1] = { "weapon[" .. w .. "]." .. f[1], f[2], W .. "." .. f[1] }
        end
    end
    local P = "gObjProp[cid][id]"
    statList(P, {
        { "peasantabsorber", "i" }, { "transport", "i" }, { "material", "i" }, { "radius", "f" }, { "rotatespeed", "f" },
        { "costpercent", "f" }, { "searchradius", "f" }, { "minattackradius", "f" }, { "mmask", "i" }, { "kmask", "i" },
        { "vision", "i" }, { "explmedia", "i" }, { "explradius", "f" }, { "media", "i" }, { "score", "i" },
        { "motionstyle", "i" }, { "usage", "i" }, { "artind", "i" }, { "farm", "i" }, { "airole", "i" }, { "aiforce", "i" },
        { "walkintervalfactor", "f" }, { "exitmaxdelay", "f" },
        { "cankill", "b", 0, 8 }, { "consume", "i", 0, 6 }, { "artdepo", "i", 0, 3 }, { "resourcebase", "b", 0, 6 },
        { "produce", "i", 0, 6 },
    }, prop)
    for _, flag in ipairs({ "bbuilding", "bwall", "bgate", "bslowdeath", "bcapture", "bcancapture", "bprotector",
                            "bshotdirection", "bshotforward", "bshotleftflank", "bshotrightflank", "bshotback", "bshowdelay",
                            "bturnoff", "bstandground", "bnohungry", "bdrummer", "bofficer", "bmercenary", "bfastunit",
                            "bpriest", "bartillery", "bartdepo", "bartprepare", "bmarket", "bcansetrally" }) do
        prop[#prop + 1] = { flag, "b", P .. "." .. flag }
    end
    for w = 0, 3 do
        local W = P .. ".weapon[" .. w .. "]"
        for _, f in ipairs({ { "enabled", "b" }, { "radiusmin", "f" }, { "addradius", "f" }, { "detectradiusmin", "f" },
                             { "detectradiusmax", "f" }, { "kind", "i" }, { "attmask", "i" } }) do
            prop[#prop + 1] = { "weapon[" .. w .. "]." .. f[1], f[2], W .. "." .. f[1] }
        end
        for i = 0, 6 do prop[#prop + 1] = { "weapon[" .. w .. "].cost[" .. i .. "]", "i", W .. ".cost[" .. i .. "]" } end
    end
    return base, prop
end

local STAT_CONV = {
    i = function(p) return "IntToStr(" .. p .. ")" end,
    f = function(p) return "FloatToStr(" .. p .. ")" end,
    b = function(p) return "BoolToStr(" .. p .. ")" end,
}

local function readStatList(h, list)
    local out = {}
    local CHUNK = 14
    for from = 1, #list, CHUNK do
        local parts = {}
        for i = from, math.min(from + CHUNK - 1, #list) do parts[#parts + 1] = STAT_CONV[list[i][2]](list[i][3]) end
        local text = game.exec([[
var s : String = ML_ARG;
var h : Integer = StrToInt(s);
var pobj : Pointer = _unit_GetTObj(h);
if pobj = nil then begin ML_RET(''); exit; end;
var cid : Integer = TObj(pobj).cid;
var id : Integer = TObj(pobj).id;
var pl : Integer = TObj(pobj).pl;
ML_RET(]] .. table.concat(parts, "+#1+") .. [[);]], tostring(h)) or ""
        local pieces = split(text, F)
        for k = 1, math.min(CHUNK, #list - from + 1) do
            local field = list[from + k - 1]
            local piece = pieces[k]
            local value
            if piece == nil then value = nil
            elseif field[2] == "b" then value = piece == "True" or piece == "1"
            elseif field[2] == "i" then value = math.tointeger(tonumber(piece)) or num(piece)
            else value = num(piece) end
            if value ~= nil then out[#out + 1] = { field[1], value } end
        end
    end
    return out
end

function units.stats(handle)
    local h = checkHandle(handle)
    if not game.exec then error("units: only server/shared scripts and pages can do this", 2) end
    local info = units.info(h)
    if not info then return nil end
    if not STAT_BASE then STAT_BASE, STAT_PROP = buildStatLists() end
    return { handle = h, player = info.player, cid = info.cid, id = info.id,
             base = readStatList(h, STAT_BASE), prop = readStatList(h, STAT_PROP) }
end

-- units.orders(handle): очередь приказов ([1] — текущий). Парам: handle — хендл. Возврат: { { type, target, x, z }, ... } (пусто — {}).
-- Сторона: только server/shared/страница. Ошибки: handle не число.
function units.orders(handle)
    local h = checkHandle(handle)
    local out = {}
    for _, rec in ipairs(split(run(string.format([[
var h : Integer = %d;
var pobj : Pointer = _unit_GetTObj(h);
if pobj = nil then begin ML_RET(''); exit; end;
var s, t : String;
var i : Integer;
for i := 0 to 11 do
if TObj(pobj).orders[i].itype <> gc_obj_order_type_none then
begin
   t := '';
   _misc_GetUnitOrderTypeByIndex(TObj(pobj).orders[i].itype, t);
   s := s + t + #1 + IntToStr(TObj(pobj).orders[i].info.trg) + #1 + FloatToStr(TObj(pobj).orders[i].info.x) + #1 +
        FloatToStr(TObj(pobj).orders[i].info.y) + #2;
end;
ML_RET(s);]], h)), R)) do
        local f = split(rec, F)
        if #f >= 4 then
            out[#out + 1] = { type = f[1], target = math.tointeger(num(f[2])), x = num(f[3]), z = num(f[4]) }
        end
    end
    return out
end
