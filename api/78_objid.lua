-- objid — СТАБИЛЬНЫЙ ID объекта поверх хендла (дополняет таблицу objects из 20_objects.lua).
--
-- ЗАЧЕМ. Хендл — это ссылка движка, она переиспользуется: объект умер, через такт новый
-- юнит получил тот же хендл, и компонент/подписка «старого» объекта прилипли к чужому.
-- ID — строка "o<N>", счётчик монотонный и в одной партии НЕ повторяется, даже если хендл
-- достался другому объекту.
--
--   objects.id(h)          --> "o12" или nil (объект не жив). Первый вызов заводит ID.
--   objects.idOf(h)        --> "o12" или nil — только посмотреть, ничего не заводя
--   objects.byId(id)       --> хендл или nil (мёртв / забыт)
--   objects.forget(h)      --> ID забытого или nil; зовёт подписчиков objects._onForget
--   objects.reset()        --> забыть всё (game.end / game.menu — делается само)
--
-- КАК ОТСЛЕЖИВАЕТСЯ ЖИЗНЬ. Подписки на события игры ставятся лениво, при первом
-- обращении (на верхнем уровне api events трогать нельзя — HANDOFF, инвариант 8):
--   unit.spawn / building.spawn   -- объект получает ID (одинаковый порядок у всех машин
--                                    в lockstep: ID раздаётся в порядке событий игры)
--                                    Если у хендла уже был ID — старый объект забыт: хендл переиспользован
--   unit.destroy / building.destroy -- ID забыт, подписчики _onForget получают (id, handle)
--   game.end / game.menu          -- всё сброшено
-- Если событие destroy пропущено, мёртвый объект ловится проверкой objects.alive(h) при
-- следующем objects.id/byId. ID, выданные по первому обращению (не по spawn), зависят от
-- порядка обращений: для shared-логики берите ID только в обработчиках событий игры.
--
-- Сторона: везде (чистая таблица в памяти, мир не меняет). Не проверено в игре.

local byHandle = {}   -- [handle] = id
local byIdMap = {}    -- [id] = handle
local nextN = 1
local lazyGen = {}   -- [handle] = сколько раз забывали (для ID вида x<h>.<g>)
local forgetHooks = {}  -- [n] = fn(id, handle)
local resetHooks = {}
local hookSeq = 0
local subscribed = false

local function say(level, text)
    local l = rawget(_ENV, "log")
    if l and l[level] then l[level](text) else
        local p = rawget(_ENV, "print")
        if p then p(text) end
    end
end

local function toHandle(h)
    h = tonumber(h)
    return h and math.tointeger(h) or nil
end

local function isAlive(h)
    if objects.alive then return objects.alive(h) end
    return true
end

-- Внутреннее: подписаться на «забывание» (components, objects.on). Возвращает токен.
function objects._onForget(fn)
    hookSeq = hookSeq + 1
    forgetHooks[hookSeq] = fn
    return hookSeq
end

function objects._onReset(fn)
    hookSeq = hookSeq + 1
    resetHooks[hookSeq] = fn
    return hookSeq
end

function objects._offHook(token)
    forgetHooks[token] = nil
    resetHooks[token] = nil
end

-- Порядок вызова подписчиков — по возрастанию токена, не по pairs (детерминизм).
local function runHooks(list, ...)
    local keys = {}
    for k in pairs(list) do keys[#keys + 1] = k end
    table.sort(keys)
    for _, k in ipairs(keys) do
        local fn = list[k]
        if fn then
            local ok, err = pcall(fn, ...)
            if not ok then say("warn", "objid: hook failed: " .. tostring(err)) end
        end
    end
end

function objects.forget(h)
    h = toHandle(h)
    if not h then return nil end
    local id = byHandle[h]
    if not id then return nil end
    byHandle[h] = nil
    byIdMap[id] = nil
    lazyGen[h] = (lazyGen[h] or 0) + 1
    runHooks(forgetHooks, id, h)
    return id
end

function objects.reset()
    byHandle, byIdMap, lazyGen = {}, {}, {}
    runHooks(resetHooks)
end

-- Два вида ID, и оба не зависят от того, КТО и КОГДА спросил:
--   "o<N>"       — выдан по событию spawn; счётчик идёт только по событиям игры (одинаковый порядок у всех машин);
--   "x<h>.<g>"   — объект, которого spawn не видел (был на карте до загрузки мода); построен из хендла и
--                  счётчика g «сколько раз этот хендл забывали». Не счётчик обращений: components.hash()
--                  не расходится между машинами из-за порядка вызовов objects.id. Считает, что в lockstep
--                  у одного объекта на всех машинах один хендл — в игре не проверено.
local function assign(h, lazy)
    local id
    if lazy then
        id = "x" .. h .. "." .. (lazyGen[h] or 0)
    else
        id = "o" .. nextN
        nextN = nextN + 1
    end
    byHandle[h] = id
    byIdMap[id] = h
    return id
end

-- События игры. Ошибка в одном обработчике не должна ломать остальные.
local function ensureEvents()
    if subscribed then return end
    local ev = rawget(_ENV, "events")
    if type(ev) ~= "table" or type(ev.on) ~= "function" then return end
    subscribed = true
    local function onSpawn(_, h)
        h = toHandle(h)
        if not h then return end
        if byHandle[h] then objects.forget(h) end   -- хендл переиспользован: старый объект ушёл молча
        assign(h)
    end
    local function onDestroy(_, h) objects.forget(h) end
    local function onEnd() objects.reset() end
    ev.on("unit.spawn", onSpawn)
    ev.on("building.spawn", onSpawn)
    ev.on("unit.destroy", onDestroy)
    ev.on("building.destroy", onDestroy)
    ev.on("game.end", onEnd)
    ev.on("game.menu", onEnd)
end

-- Включить подписки явно (для objects.on и стендов). Возвращает nil.
function objects._ensureEvents() ensureEvents() end

function objects.idOf(h)
    h = toHandle(h)
    return h and byHandle[h] or nil
end

function objects.id(h)
    ensureEvents()
    h = toHandle(h)
    if not h or h == 0 then return nil end
    local id = byHandle[h]
    if id then
        if isAlive(h) then return id end
        objects.forget(h)
        return nil
    end
    if not isAlive(h) then return nil end
    return assign(h, true)
end

function objects.byId(id)
    ensureEvents()
    local h = byIdMap[id]
    if not h then return nil end
    if not isAlive(h) then
        objects.forget(h)
        return nil
    end
    return h
end

-- Ключ сортировки ID: "o12" -> 12 (порядок появления); "x-5.0" -> 1e12 + |хендл|*1000 + поколение (после всех o).
-- Возвращает число или nil. Порядок один и тот же на всех машинах.
function objects.idNumber(id)
    if type(id) ~= "string" then return nil end
    local n = id:match("^o(%d+)$")
    if n then return tonumber(n) end
    local h, g = id:match("^x(%-?%d+)%.(%d+)$")
    if h then return 1e12 + math.abs(tonumber(h)) * 1000 + tonumber(g) end
    return nil
end
