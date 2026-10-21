-- pathfind — запросы поиска пути: БПЛА, колонны, время прибытия, отладка застреваний.
--
-- Только запросы (мир не меняют): работают на server/shared и на client.
-- Вне партии нативы падают. Защита: проверка партии, числовых аргументов и живости
-- объекта до натива (иначе краш в движке); падение натива не бросает исключение,
-- а возвращает nil, "причина" — проверяйте второй результат.
--
--   local rc = pathfind.calculate(h, x, z)   -- синхронный поиск пути юнита к точке
--   local rc = pathfind.calculateAdv(h, x, z, { clear = true, depth = 200 })
--   local d = pathfind.distance(x1, z1, x2, z2)   -- длина пути по топологии (не прямая!)
--   local ready = pathfind.groupReady(grHandle)   -- группа досчитала путь
--
-- rc у calculate — код результата движка (0 — путь найден; точные коды зависят от
-- версии игры, ненулевой — разбирайте через dbg.ray и world.pos).

pathfind = {}

-- Ненулевой хендл объекта/группы. Возвращает integer. Ошибки: не число или 0.
local function checkHandle(h, where)
    h = math.tointeger(tonumber(h))
    if not h or h == 0 then error("pathfind." .. where .. ": handle must be a non-zero number", 3) end
    return h
end

-- Число (координата). Ошибки: не число, NaN или inf.
local function num(v, name)
    local n = tonumber(v)
    if not n or n ~= n or n == math.huge or n == -math.huge then
        error("pathfind: " .. name .. " must be a number", 3)
    end
    return n
end

-- Проверка партии. Ошибки: вне партии (проверяйте game.isInGame()).
local function inGame(where)
    if not game.isInGame() then
        error("pathfind." .. where .. ": no active game (check game.isInGame())", 3)
    end
end

-- Объект должен быть жив: pathfind-нативы на мёртвом/освобождённом хендле падают
-- внутри движка (SEH ловит, но состояние игры после этого ненадёжно). Проверяем
-- ДО натива через objects.alive (IsGameObjectByHandle + список уничтоженных).
local function live(h, where)
    if not (objects and objects.alive) then
        error("pathfind." .. where .. ": objects.alive is unavailable, refusing to call native", 3)
    end
    if not objects.alive(h) then
        error("pathfind." .. where .. ": object handle " .. tostring(h) .. " is dead or invalid", 3)
    end
    return h
end

-- Вызов натива под pcall. Нет натива -> понятная ошибка; падение натива -> nil, "текст".
local function nativeCall(name, ...)
    -- native наполняется лениво через __index, rawget тут не годится
    local okGet, fn = pcall(function() return native[name] end)
    if not okGet or type(fn) ~= "function" then
        return nil, "native " .. name .. " is not available in this build"
    end
    local ok, a, b, c = pcall(fn, ...)
    if not ok then return nil, "native " .. name .. " failed: " .. tostring(a) end
    return a, b, c
end

-- Синхронный поиск пути юнита к (x, z). Параметры: h — хендл юнита; x, z — мировые координаты; useClear (по умолчанию true) — забыть старый путь. Возвращает код движка (0 — путь найден). Сторона: любая (только запрос, мир не меняет). Ошибки: вне партии; h нулевой/не число; x/z не числа.
-- Синхронный поиск пути юнита к (x, z). useClear=true — забыть старый путь.
function pathfind.calculate(h, x, z, useClear)
    inGame("calculate")
    h = live(checkHandle(h, "calculate"), "calculate")
    return nativeCall("GameObjectCalcPathByHandle", h,
        num(x, "x"), num(z, "z"), false, useClear ~= false)
end

-- Расширенный поиск пути. Параметры: h — хендл юнита; x, z — цель (мировые); opts.fromX/fromZ — старт (иначе от юнита), opts.clear (по умолчанию true), opts.depth (0 — default игры). Возвращает код движка (0 — путь найден). Сторона: любая. Ошибки: вне партии; h нулевой; opts не таблица; координаты не числа.
-- Расширенный поиск: от своей или заданной точки, с глубиной волны.
-- opts = { fromX=, fromZ=, clear = true, depth = 0 (0 — по умолчанию игры) }.
function pathfind.calculateAdv(h, x, z, opts)
    inGame("calculateAdv")
    h = live(checkHandle(h, "calculateAdv"), "calculateAdv")
    opts = opts or {}
    if type(opts) ~= "table" then error("pathfind.calculateAdv: opts must be a table", 2) end
    local depth = math.tointeger(tonumber(opts.depth or 0)) or 0
    if opts.fromX ~= nil or opts.fromZ ~= nil then
        return nativeCall("GameObjectCalcPathExtByHandle", h, num(opts.fromX, "fromX"),
            num(opts.fromZ, "fromZ"), num(x, "x"), num(z, "z"),
            false, opts.clear ~= false)
    end
    return nativeCall("GameObjectCalcPathAdvByHandle", h, num(x, "x"), num(z, "z"),
        false, opts.clear ~= false, 0, 0, depth, "", false)
end

-- Длина пути между точками по проходимости (с учётом препятствий). Параметры: x1, z1, x2, z2 — мировые координаты; irregular — считать через нерегулярную сетку (точнее, медленнее). Возвращает длину (число). Сторона: любая. Ошибки: вне партии; координаты не числа.
-- Длина пути между точками по проходимости (с учётом препятствий).
-- irregular=true — считать через нерегулярную сетку (точнее, медленнее).
function pathfind.distance(x1, z1, x2, z2, irregular)
    inGame("distance")
    return nativeCall("TopologyGetPathDistance", num(x1, "x1"), num(z1, "z1"),
        num(x2, "x2"), num(z2, "z2"), irregular == true)
end

-- Группа (хендл группы, не юнита) закончила считать путь. Параметры: grHandle — хендл группы. Возвращает boolean. Сторона: любая. Ошибки: вне партии; хендл нулевой/не число.
-- Группа (хендл группы, не юнита) закончила считать путь.
function pathfind.groupReady(grHandle)
    inGame("groupReady")
    return nativeCall("GroupGetFindPathByHandle", checkHandle(grHandle, "groupReady"))
end
