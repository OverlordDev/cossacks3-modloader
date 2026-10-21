-- builtin: автостатус Steam Rich Presence на всех экранах.
--
-- game.menu    -> "В главном меню" (ключи матча стираются)
-- game.prepare -> "В лобби" / "Настройка игры" (есть режим сети, карты ещё нет)
-- game.start   -> "В партии": карта, режим (2v2/FFA), соперники (ники врагов)
-- game.end     -> очистить
-- Троттлинг и дедуп — внутри steam.setMatch (api/58_steam.lua).

local function safe(fn, ...)
    local ok, r = pcall(fn, ...)
    if ok then return r end
    return nil
end

-- Статусы на языке игры (module locale, api/86_locale.lua): ru / en / uk. Язык берётся из профиля игры; если
-- locale недоступен, остаются прежние русские строки. Значения gProfile.lang в игре не проверены.
local STRINGS = {
    ru = { single = "Одиночная", menu = "В главном меню", setup = "Настройка игры", lobby = "В лобби", match = "В партии" },
    en = { single = "Single player", menu = "In the main menu", setup = "Game setup", lobby = "In the lobby", match = "In a match" },
    uk = { single = "Одинока гра", menu = "У головному меню", setup = "Налаштування гри", lobby = "У лобі", match = "У партії" },
}
local L = select(2, pcall(function()
    locale.loadMod("steam_presence", { strings = STRINGS })
    return locale.bind("steam_presence")
end))
if type(L) ~= "table" then L = nil end

local function tr(key)
    if L then
        local ok, text = pcall(L.get, key, nil, STRINGS.ru[key])
        if ok and type(text) == "string" then return text end
    end
    return STRINGS.ru[key]
end

-- "2v2" / "3x3" / "FFA 4" по живым игрокам и командам.
local function modeText()
    local list = safe(players.list) or {}
    if #list == 0 then return game.mode() == "offline" and tr("single") or game.mode() end
    local teams = {}
    for _, p in ipairs(list) do
        teams[p.team or 0] = (teams[p.team or 0] or 0) + 1
    end
    local sizes = {}
    for _, n in pairs(teams) do sizes[#sizes + 1] = n end
    table.sort(sizes)
    if #sizes == 2 then return sizes[1] .. "v" .. sizes[2] end
    if #sizes > 2 then return "FFA " .. #list end
    return tr("single")
end

-- Ники врагов (не своя команда), максимум 3.
local function opponents()
    local list = safe(players.list) or {}
    local me = safe(players.me)
    local myTeam = nil
    for _, p in ipairs(list) do
        if p.index == me then myTeam = p.team break end
    end
    local out = {}
    for _, p in ipairs(list) do
        if p.team ~= myTeam and p.name and p.name ~= "" then
            out[#out + 1] = p.name
            if #out >= 3 then break end
        end
    end
    return out
end

local function mapName()
    local info = safe(map.info)
    if type(info) == "table" and info.name and info.name ~= "" then
        return tostring(info.name)
    end
    return nil
end

events.on("game.menu", function()
    steam.clear()
    steam.setMatch({ status = tr("menu") })
end)

events.on("game.prepare", function()
    steam.clear()
    local mode = game.mode()
    local where = (mode == "offline") and tr("setup") or tr("lobby")
    steam.setMatch({ status = where, mode = modeText() })
end)

events.on("game.start", function()
    steam.clear()
    steam.setMatch({ status = tr("match"), map = mapName(),
                     mode = modeText(), opponents = opponents() })
end)

events.on("game.end", function()
    steam.clear()
end)
