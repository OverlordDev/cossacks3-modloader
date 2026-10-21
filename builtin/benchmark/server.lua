-- ОТКЛЮЧЕНО, НЕ РАБОТАЕТ (2026-09-29): бенчмарк снимал FPS при нарастающем числе юнитов, но тема оптимизации толпы
-- отложена, а сам спавн в партии ставит объекты без записи в стране игрока (ошибки "not a country member"),
-- и уборка после замера роняла игру. Файл не удалён — как заметка. Чтобы включить для отладки: ENABLED = true.
local ENABLED = false
if not ENABLED then
    return
end

-- Бенчмарк — серверная половина: ставит и убирает объекты. Мир меняет только она.
--
-- Всё по просьбе клиента (net.send -> net.on) и только в одиночной игре с dev.txt. Расстановка детерминирована:
-- юнит i всегда встаёт в одну и ту же клетку сетки, здание j — в одну и ту же клетку своей. Поэтому два
-- прогона видят одну картинку, а ступени растут строго "по нарастающей": на каждой добавляются только новые.
if not game.dev then
    return
end

-- Из юнитов, что игра создаёт сама (data/objects/units/*.prop). Раса объекта в движке — 'units' /
-- 'buildings' (gc_racename_*, dogenerate.inc), а не нация. Кавалерия тяжелее пехоты — берём её тоже.
-- В игре не проверено: имена взяты из data/objects, а не из живой партии.
local UNITS = { "musketeer18", "pikeman18", "dragoon18" }
local BUILDING = "ukrhou"          -- запасной вариант; в начале замера берём дом СВОЕЙ нации (см. bench.begin)

local COLS, SPACING = 55, 1.1      -- сетка юнитов: почти квадрат (3000 юнитов ~ 55x55, около 60x60 м), чтобы толпа
                                   -- влезала в кадр: то, что за кадром, движок не рисует и в замере не участвует
local CLEAR_PER_TICK = 60          -- убирать медленнее, чем ставить: удаление трогает больше связанных структур игры
local PER_TICK = 300               -- сколько объектов ставить за тик. Кадр на это время подвисает, но прогрев
                                   -- (settle) идёт после спавна, в замер зависание не попадает

local center                        -- деревня игрока: точно суша
local spawned = {}                  -- все наши хендлы (для уборки)
local queue = {}                    -- задания { kind, index }
local counts = { units = 0, buildings = 0 } -- сколько уже стоит
local failed = 0
local busy, clearing, deselect = false, false, false

local function offline()
    return game.mode() == "offline" and game.isInGame()
end

local function unitPos(i)
    return center.x - COLS * SPACING / 2 + (i % COLS) * SPACING,
           center.z + 30 + math.floor(i / COLS) * SPACING
end

-- Здания по обе стороны от блока юнитов, в кадре: 4 колонки слева и справа, ряды через 14 м.
local function buildingPos(j)
    local side = j % 2 == 0 and -1 or 1
    local col = math.floor(j / 2) % 4
    local row = math.floor(j / 8)
    return center.x + side * (45 + col * 13), center.z + 30 + row * 14
end

net.on("bench.begin", function()
    if not offline() then return end
    -- Объекты прошлого прогона в партии остаются (уборка ронла интерфейс игры): считать поверх них нельзя —
    -- ступень "0 юнитов" показала бы старую толпу. Для нового прогона — новая партия.
    if counts.units > 0 or counts.buildings > 0 then
        net.broadcast("bench.dirty", true)
        return
    end
    local me = players.me()
    center = nil
    for _, p in ipairs(players.list()) do
        if p.index == me then
            center = { x = p.startx, z = p.starty }
        end
    end
    if not center then
        log.warn("не нашёл стартовую точку игрока")
        return
    end
    -- Дом своей нации: чужое здание игра ругает ("not a country member") и оно не настоящее. Ищем среди
    -- объектов игрока базовое имя вида "xxxhou" (у зданий игры: <нация><тип>, например ukrhou).
    local ph = native.GetPlayerHandleByIndex(me)
    for i = 0, native.GetPlayerGameObjectsCountByHandle(ph) - 1 do
        local name = native.GetGameObjectBaseNameByHandle(native.GetGameObjectHandleByIndex(i, ph))
        if type(name) == "string" and name:match("^%a%a%ahou$") then
            BUILDING = name
            break
        end
    end
    log.info("здание для замера: " .. BUILDING)
    -- Куда смотреть камере: середина блока юнитов, если он заполнен до 3000 (55 рядов).
    net.broadcast("bench.ready", { x = center.x, z = center.z + 30 + 27 * SPACING })
end)

-- data = { units = N, buildings = M } — сколько должно стоять ВСЕГО; ставим разницу.
net.on("bench.spawn", function(data)
    if not offline() or not center or type(data) ~= "table" then return end
    local units, buildings = tonumber(data.units) or 0, tonumber(data.buildings) or 0
    for i = counts.units, units - 1 do
        queue[#queue + 1] = { "unit", i }
    end
    for j = counts.buildings, buildings - 1 do
        queue[#queue + 1] = { "building", j }
    end
    counts.units = math.max(counts.units, units)
    counts.buildings = math.max(counts.buildings, buildings)
    busy = true
end)

net.on("bench.clear", function()
    if not offline() then return end
    queue = {}
    clearing = true
    deselect = true
end)

local function place(job)
    local kind, index = job[1], job[2]
    local h
    local ok, err = pcall(function()
        if kind == "unit" then
            local x, z = unitPos(index)
            h = world.spawn({ race = "units", base = UNITS[index % #UNITS + 1], x = x, z = z })
        else
            local x, z = buildingPos(index)
            h = world.spawn({ race = "buildings", base = BUILDING, x = x, z = z })
        end
    end)
    if ok and h then
        spawned[#spawned + 1] = h
    else
        failed = failed + 1
        if failed <= 3 then log.warn("не поставился объект: " .. tostring(err or "игра отказала")) end
    end
end

events.on("game.tick", function()
    if clearing then
        -- Выделение держит ссылки на объекты: удалим их из-под него — интерфейс упадёт при отрисовке
        -- (ACCESS_VIOLATION в WM_PAINT). Поэтому сначала снимаем выделение штатной процедурой игры.
        if deselect then
            deselect = false
            game.exec("_control_DeselectAllUnits(True);")
            return
        end
        for _ = 1, CLEAR_PER_TICK do
            local h = table.remove(spawned)
            if not h then break end
            pcall(world.destroyNow, h)
        end
        if #spawned == 0 then
            clearing, busy = false, false
            counts.units, counts.buildings, failed = 0, 0, 0
            net.broadcast("bench.cleared", true)
        end
        return
    end
    if not busy then return end
    for _ = 1, PER_TICK do
        local job = table.remove(queue, 1)
        if not job then break end
        place(job)
    end
    if #queue == 0 then
        busy = false
        net.broadcast("bench.spawned", { units = counts.units, buildings = counts.buildings, failed = failed })
    end
end)

events.on("game.end", function()
    spawned, queue = {}, {}
    counts.units, counts.buildings, failed = 0, 0, 0
    busy, clearing, deselect, center = false, false, false, nil
end)
