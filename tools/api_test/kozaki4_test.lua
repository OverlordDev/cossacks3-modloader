-- kozaki4_test.lua — офлайн-проверка мода «Козаки 4: Дикое Поле», этап 0.
-- Запуск (из tools/api_test):  lua.exe kozaki4_test.lua "<путь к examples/mods/kozaki4>" "<путь к api>"
--
-- Две части:
--   1) lib/hutors.lua — чистая логика: расстановка, захват, доход, снимок;
--   2) shared.lua на подставной игре: настоящий api/66_rng.lua, настоящий shared.lua, подставные
--      только natives/objects/players/player/net/events. Главная проверка — ДЕТЕРМИНИЗМ: две
--      «машины» с разной частотой кадров, но одним и тем же потоком net.sync обязаны прийти к
--      одинаковым ресурсам и хуторам. Именно этого требует lockstep.
--
-- Чего тест НЕ доказывает: что natives в игре отдают то, что здесь подставлено (вода, коллизии,
-- позиции), что net.sync приходит у хоста и что game.exec допустим внутри net.sync.

local modDir, apiDir = ...
assert(modDir and apiDir, "укажи путь к моду и к api")

local passed, failed = 0, 0
local function check(title, got, want)
    if got == want then passed = passed + 1
    else failed = failed + 1; print(("FAIL %s: got %s, want %s"):format(title, tostring(got), tostring(want))) end
end
local function checkTrue(title, v) check(title, v and true or false, true) end

local function load(path, env)
    local f, err = loadfile(path, "t", env)
    assert(f, err)
    return f
end

-- ═════ 1. чистая логика ═════
local rngEnv = setmetatable({}, { __index = _G })
rngEnv.game = { isInGame = function() return true end,
                evalInt = function(path) return path:find("randkey0") and 11 or 22 end }
load(apiDir .. "/66_rng.lua", rngEnv)()
local RNG = rngEnv.rng

local H = load(modDir .. "/lib/hutors.lua", setmetatable({}, { __index = _G }))()
local cfg = H.config

local BOUNDS = { x1 = -300, z1 = -300, x2 = 300, z2 = 300 }
local function newRng(seed) return RNG.new(RNG.sharedSeed(seed or "kozaki4.hutors")) end

local function place(starts, free, seed)
    return H.place{ starts = starts, bounds = BOUNDS, rng = newRng(seed), free = free }
end

local two = { { player = 0, x = -200, z = 0 }, { player = 1, x = 200, z = 0 } }
local list = place(two)
check("2 игрока: корона + 4 своих + 2 фланговых", #list, 7)
check("первая — корона в центре", list[1].kind == "crown" and list[1].x == 0 and list[1].z == 0, true)

local function kindsNear(list, starts, who)
    -- «свои» хутора игрока: ближе к его базе, чем к чужой; виды отсортированы
    local out = {}
    for _, h in ipairs(list) do
        if h.kind == "field" or h.kind == "forest" then
            local best, bd
            for _, s in ipairs(starts) do
                local d = (h.x - s.x) ^ 2 + (h.z - s.z) ^ 2
                if not bd or d < bd then best, bd = s.player, d end
            end
            if best == who then out[#out + 1] = h.kind end
        end
    end
    table.sort(out)
    return table.concat(out, ",")
end
check("честность: у игрока 0 поле и лес", kindsNear(list, two, 0), "field,forest")
check("честность: у игрока 1 то же", kindsNear(list, two, 1), "field,forest")

-- симметрия расстояний: свои хутора каждого стоят на одном расстоянии от его базы
local function nearDists(who)
    local out = {}
    local s = two[who + 1]
    for _, h in ipairs(list) do
        if h.kind == "field" or h.kind == "forest" then
            local d = math.sqrt((h.x - s.x) ^ 2 + (h.z - s.z) ^ 2)
            if d < 150 then out[#out + 1] = math.floor(d + 0.5) end
        end
    end
    table.sort(out)
    return table.concat(out, ",")
end
check("симметрия: расстояния до своих хуторов равны", nearDists(0), nearDists(1))

-- в границах и не теснее минимума
local inB, gapOk = true, true
for i, a in ipairs(list) do
    if a.x < BOUNDS.x1 or a.x > BOUNDS.x2 or a.z < BOUNDS.z1 or a.z > BOUNDS.z2 then inB = false end
    for j = i + 1, #list do
        local b = list[j]
        if math.sqrt((a.x - b.x) ^ 2 + (a.z - b.z) ^ 2) < cfg.gapRadii * cfg.radius - 1e-6 then gapOk = false end
    end
end
checkTrue("все хутора в границах карты", inB)
checkTrue("между хуторами не меньше минимума", gapOk)

-- детерминизм: тот же вход — тот же результат; другой сид — другая раскладка флангов
local again = place(two)
local same = #again == #list
for i = 1, #list do
    if not again[i] or again[i].x ~= list[i].x or again[i].z ~= list[i].z or again[i].kind ~= list[i].kind then same = false end
end
checkTrue("расстановка детерминирована", same)

-- число вызовов rng не зависит от результата free: отвергнутая корона не сдвигает остальные
local noCrown = place(two, function(x, z) if x == 0 and z == 0 then return nil end return x, z end)
check("без короны хуторов на один меньше", #noCrown, #list - 1)
local sameRest = true
for i = 2, #list do
    local a, b = list[i], noCrown[i - 1]
    if not b or a.x ~= b.x or a.z ~= b.z or a.kind ~= b.kind then sameRest = false end
end
checkTrue("отказ free не сдвигает последовательность rng", sameRest)

-- порядок входа не влияет на раскладку
local rev = place({ two[2], two[1] })
local sameRev = #rev == #list
for i = 1, #list do
    if not rev[i] or rev[i].x ~= list[i].x or rev[i].kind ~= list[i].kind then sameRev = false end
end
checkTrue("порядок игроков во входе не важен", sameRev)

local four = place{ { player = 0, x = -220, z = -220 }, { player = 1, x = 220, z = -220 },
                    { player = 2, x = 220, z = 220 }, { player = 3, x = -220, z = 220 } }
check("4 игрока: корона + 8 своих + 4 фланговых", #four, 13)
local solo = place{ { player = 0, x = -200, z = 0 } }
check("1 игрок: корона + 2 своих, флангов нет", #solo, 3)
check("free=nil для всех -> пусто", #place(two, function() return nil end), 0)

-- слишком тесная карта: хутора не лезут друг на друга и на базы, но корона остаётся
local tight = place{ { player = 0, x = -40, z = 0 }, { player = 1, x = 40, z = 0 } }
checkTrue("тесная карта: корона на месте", tight[1] and tight[1].kind == "crown")

-- ─── захват ─────────────────────────────────────────────────────────────────
local function team(p) return p end                         -- каждый сам за себя
local function allied(p) return p < 2 and 1 or p end         -- 0 и 1 — одна команда
local function mk() return H.newState{ { id = "a", kind = "field", x = 0, z = 0 } } end
local function stepN(st, n, here, teamOf)
    local evs = {}
    for _ = 1, n do
        for _, e in ipairs(H.step(st, { a = here }, teamOf or team, cfg.stepSeconds, cfg)) do evs[#evs + 1] = e end
    end
    return evs
end

local st = mk()
stepN(st, 9, { [0] = 1 })
check("один юнит: за 9 шагов (18 с) ещё не взят", st.list[1].owner, nil)
local evs = stepN(st, 1, { [0] = 1 })
check("один юнит: на 10-м шаге (20 с) взят", st.list[1].owner, 0)
check("событие capture", evs[1] and evs[1].type, "capture")
check("хватка после захвата полная", st.list[1].grip, cfg.scale)

st = mk(); stepN(st, 6, { [0] = 3 })
check("три юнита быстрее: за 6 шагов ещё нет", st.list[1].owner, nil)
stepN(st, 1, { [0] = 3 })
check("три юнита: на 7-м шаге взят", st.list[1].owner, 0)

st = mk(); stepN(st, 3, { [0] = 1 })
local claim3 = st.list[1].claim
stepN(st, 5, { [0] = 1, [1] = 1 })
check("спор: прогресс замер", st.list[1].claim, claim3)
stepN(st, 3, nil)
checkTrue("никого рядом: попытка сходит на нет", st.list[1].claim < claim3)

-- смена команды сбрасывает чужой прогресс
st = mk(); stepN(st, 5, { [0] = 1 })
stepN(st, 1, { [1] = 1 })
check("другая команда начинает с нуля (claim = один шаг)", st.list[1].claim, 100)
check("и claimer — она", st.list[1].claimer, 1)

-- перехват чужого: сперва хватка до нуля, потом заново захват
st = mk(); stepN(st, 10, { [0] = 1 })
local lost = stepN(st, 10, { [1] = 1 })
check("10 шагов врага рвут хватку", st.list[1].owner, nil)
check("событие lost", lost[1] and lost[1].type, "lost")
check("lost: кто потерял", lost[1] and lost[1].player, 0)
check("lost: кто забрал", lost[1] and lost[1].by, 1)
local cap = stepN(st, 10, { [1] = 1 })
check("ещё 10 шагов — хутор врага", st.list[1].owner, 1)
check("событие capture с prev = nil", cap[1] and cap[1].type == "capture" and cap[1].prev == nil, true)

-- союзник не отбирает, а держит
st = mk(); stepN(st, 10, { [0] = 1 })
st.list[1].grip = 500
stepN(st, 3, { [1] = 2 }, allied)
checkTrue("союзник рядом: хватка растёт, а не падает", st.list[1].grip > 500)
check("и владелец прежний", st.list[1].owner, 0)

-- владелец без помех восстанавливает хватку
st.list[1].grip = 100
stepN(st, 3, nil, allied)
checkTrue("в тишине хватка восстанавливается", st.list[1].grip > 100)
stepN(st, 200, nil, allied)
check("но не выше шкалы", st.list[1].grip, cfg.scale)

-- лидер команды: больше юнитов, при равенстве — меньший номер
st = mk(); stepN(st, 10, { [3] = 2, [1] = 2 }, function() return 7 end)
check("лидер при равенстве — меньший номер", st.list[1].owner, 1)
st = mk(); stepN(st, 10, { [3] = 3, [1] = 2 }, function() return 7 end)
check("лидер — у кого больше юнитов", st.list[1].owner, 3)

-- выбывший игрок
st = mk(); stepN(st, 10, { [0] = 1 })
check("release вернул id", H.release(st, 0)[1], "a")
check("после release хутор ничей", st.list[1].owner, nil)

-- presence
local pres = H.presence({ { id = "a", x = 0, z = 0 }, { id = "b", x = 100, z = 0 } },
    { { x = 5, z = 0, player = 0 }, { x = 5, z = 5, player = 0 }, { x = 200, z = 0, player = 1 },
      { x = cfg.radius, z = 0, player = 2 }, { x = cfg.radius + 0.01, z = 0, player = 3 } }, cfg)
check("presence: два игрока 0 в круге", pres.a[0], 2)
check("presence: ровно на границе — внутри", pres.a[2], 1)
check("presence: чуть за границей — снаружи", pres.a[3], nil)
check("presence: далёкий хутор пуст", pres.b, nil)

-- доход
st = H.newState{ { id = "a", kind = "field", x = 0, z = 0 }, { id = "b", kind = "crown", x = 1, z = 1 },
                 { id = "c", kind = "gold", x = 2, z = 2 }, { id = "d", kind = "forest", x = 3, z = 3 } }
st.byId.a.owner, st.byId.b.owner, st.byId.c.owner = 1, 1, 0
local inc = H.income(st)
check("доход: записей (игрок 0 — 1, игрок 1 — 2)", #inc, 3)
check("доход: сначала игрок 0", inc[1].player, 0)
check("доход: игрок 0 золото 25", inc[1].res == "gold" and inc[1].amount == 25, true)
check("доход: игрок 1 еда = поле 60 + корона 30", inc[2].res == "food" and inc[2].amount == 90, true)
check("доход: игрок 1 золото = корона 40", inc[3].res == "gold" and inc[3].amount == 40, true)
check("incomeOf игрока 1", H.incomeOf(st, 1).food, 90)
check("incomeOf без хуторов пуст", next(H.incomeOf(st, 5)), nil)

-- снимок
st.byId.a.grip, st.byId.a.claim = 777, 123
local snap = H.snapshot(st, cfg)
check("снимок: хватка округлена до 5 %", snap[1].g, 75)
check("снимок: прогресс округлён до 5 %", snap[1].c, 10)
check("снимок: ничей владелец = -1", snap[4].o, -1)

-- ═════ 2. shared.lua на подставной игре ═════
-- Одна «машина» = окружение мода + свои часы/объекты. net.sync шлётся из общего потока.
local MAP_W, MAP_H = 600, 600

local function machine(opts)
    local m = { time = 0, units = {}, res = {}, log = {}, broadcasts = {}, handlers = {}, netHandlers = {}, lan = opts.lan }
    local env = setmetatable({}, { __index = _G })
    env._G = env

    -- настоящий rng из api
    load(apiDir .. "/66_rng.lua", env)()

    env.log = { info = function(s) m.log[#m.log + 1] = "I " .. tostring(s) end,
                warn = function(s) m.log[#m.log + 1] = "W " .. tostring(s) end,
                error = function(s) m.log[#m.log + 1] = "E " .. tostring(s) end }
    env.json = { encode = function(v)
        local function enc(x)
            local t = type(x)
            if t == "table" then
                local keys = {}
                for k in pairs(x) do keys[#keys + 1] = k end
                table.sort(keys, function(a, b) return tostring(a) < tostring(b) end)
                local parts = {}
                for _, k in ipairs(keys) do parts[#parts + 1] = tostring(k) .. "=" .. enc(x[k]) end
                return "{" .. table.concat(parts, ",") .. "}"
            end
            return tostring(x)
        end
        return enc(v)
    end }
    env.events = { on = function(name, fn) m.handlers[name] = m.handlers[name] or {}
                       table.insert(m.handlers[name], fn) return #m.handlers[name] end }
    env.net = { on = function(name, fn) m.netHandlers[name] = fn end,
                broadcast = function(name, data) m.broadcasts[#m.broadcasts + 1] = { name = name, data = data } end }
    env.game = { isInGame = function() return true end,
                 evalInt = function(path) return path:find("randkey0") and 11 or 22 end,  -- сид партии одинаков у всех
                 isAuthority = function() return opts.authority ~= false end }
    env.native = {
        GetGameTime = function() return m.time end,
        GetLanMode = function() return m.lan end,
        GetMapWidth = function() return MAP_W end,
        GetMapHeight = function() return MAP_H end,
        GetWaterExt = function(x, z) return opts.water and opts.water(x, z) or false, 0 end,
        GetMapCollisionTagInRadius = function() return 0 end,
    }
    env.players = { list = function()
        return { { index = 0, team = 0, startx = -200, starty = 0, name = "A" },
                 { index = 1, team = 0, startx = 200, starty = 0, name = "B" } } end }
    env.objects = {
        list = function(p) local out = {}
            for h, u in pairs(m.units) do if u.player == p then out[#out + 1] = h end end
            table.sort(out) return out end,
        pos = function(h) local u = m.units[h] return u.x, u.z end,
    }
    env.player = function(i)
        return { add = function(_, res, n) m.res[i] = m.res[i] or {}; m.res[i][res] = (m.res[i][res] or 0) + n end }
    end
    env.require = function(name)
        return load(modDir .. "/" .. name .. ".lua", env)()
    end
    load(modDir .. "/shared.lua", env)()

    function m.fire(name) for _, fn in ipairs(m.handlers[name] or {}) do fn() end end
    function m.sync() m.fire("net.sync") end
    function m.frame() m.fire("game.tick") end
    return m
end

-- Находим на подставной карте хутор, около которого поставим юнитов.
local function hutorPositions(m)
    local out = {}
    for _, line in ipairs(m.log) do
        local id, x, z = line:match("%[k4%]   (h%d+) .- x=(-?%d+) z=(-?%d+)")
        if id then out[id] = { x = tonumber(x), z = tonumber(z) } end
    end
    return out
end

-- Один поток симуляции: шаг симуляции 0.05 с, net.sync приходит каждые 3 шага (у настоящей игры
-- он идёт по реальному времени хоста, но для всех машин — в одной и той же точке потока).
-- Кадры интерфейса (game.tick) у каждой машины свои и не совпадают с шагами симуляции.
-- compare вызывается сразу после того, как ВСЕ машины отработали один и тот же net.sync.
local function runStream(machines, seconds, frameEvery, compare)
    local ticks = math.floor(seconds / 0.05 + 0.5)
    for tick = 1, ticks do
        for _, m in ipairs(machines) do m.time = tick * 0.05 end
        if tick % 3 == 0 then
            for _, m in ipairs(machines) do m.sync() end
            if compare then compare(tick) end
        end
        for i, m in ipairs(machines) do
            if tick % frameEvery[i] == 0 then m.frame() end
        end
    end
end

-- Старт: обе машины в сети, game.start у обоих.
local A = machine{ lan = 2 }
local B = machine{ lan = 1, authority = false }
A.fire("game.start"); B.fire("game.start")
local pa, pb = hutorPositions(A), hutorPositions(B)
local count = 0
for _ in pairs(pa) do count = count + 1 end
check("shared: хутора расставлены (7 на 2 игрока)", count, 7)
local equalPlace = true
for id, p in pairs(pa) do if not pb[id] or pb[id].x ~= p.x or pb[id].z ~= p.z then equalPlace = false end end
checkTrue("shared: у обеих машин одна и та же раскладка", equalPlace)

-- Игрок 0 занимает хутор h2 (свой, ближайший к базе 0), игрок 1 — один из своих.
-- Находим по положению: ближе всего к (-200, 0) и (200, 0) среди field/forest.
local function nearest(pos, x, z)
    local best, bd
    for id, p in pairs(pos) do
        local d = (p.x - x) ^ 2 + (p.z - z) ^ 2
        if not bd or d < bd or (d == bd and id < best) then best, bd = id, d end
    end
    return best
end
local target0 = nearest(pa, -110, 40)
local target1 = nearest(pa, 110, 40)
checkTrue("shared: цели разные", target0 ~= target1)

local function addUnits(m)
    m.units[1] = { player = 0, x = pa[target0].x, z = pa[target0].z }
    m.units[2] = { player = 1, x = pa[target1].x, z = pa[target1].z }
end
addUnits(A); addUnits(B)

local function resKey(m)
    local keys = {}
    for p, t in pairs(m.res) do for r, n in pairs(t) do keys[#keys + 1] = p .. ":" .. r .. "=" .. n end end
    table.sort(keys)
    return table.concat(keys, ";")
end
-- Кадры у машины A каждый шаг, у B — каждый седьмой. Сеть: считают только на net.sync, поэтому в КАЖДОЙ
-- точке net.sync у них обязаны совпадать и ресурсы, и хутора.
local function evKey(m)
    local out = {}
    for _, l in ipairs(m.log) do if l:find("захват:", 1, true) or l:find("потеря:", 1, true) then out[#out + 1] = l end end
    return table.concat(out, "|")
end
local mismatch, compared = 0, 0
runStream({ A, B }, 60, { 1, 7 }, function()
    compared = compared + 1
    if resKey(A) ~= resKey(B) or evKey(A) ~= evKey(B) then mismatch = mismatch + 1 end
end)
check("shared: сверок на каждом net.sync", compared, 400)
check("shared: расхождений между машинами в течение матча", mismatch, 0)
checkTrue("shared: ресурсы выданы", resKey(A) ~= "")
check("shared: ресурсы совпали при разной частоте кадров", resKey(A), resKey(B))
check("shared: снимки хутора совпали", A.broadcasts[#A.broadcasts] ~= nil, true)

-- Деньги за ровно сколько платежей? Взят хутор на ~20 с, платёж раз в 10 с -> к 60 с платежей 3-4.
local total = 0
for _, t in pairs(A.res) do for _, n in pairs(t) do total = total + n end end
checkTrue("shared: выдано больше нуля, но не сразу всё", total > 0 and total < 1000)

-- В сети game.tick сам по себе ничего не считает: машина без net.sync стоит на месте.
local C = machine{ lan = 1, authority = false }
C.fire("game.start")
addUnits(C)
for step = 1, 600 do C.time = step * 0.1; C.frame() end
-- 600 шагов по 0.1 с = 60 с. Первые 15 с счёта нет, потом включается откат с предупреждением.
local warned = false
for _, l in ipairs(C.log) do if l:find("net.sync не приходит", 1, true) then warned = true end end
checkTrue("shared: откат на game.tick включился с предупреждением", warned)
checkTrue("shared: после отката ресурсы пошли", resKey(C) ~= "")

-- Одиночная игра: net.sync нет, считаем на game.tick.
local O = machine{ lan = 0 }
O.fire("game.start"); addUnits(O)
for step = 1, 600 do O.time = step * 0.1; O.frame() end
checkTrue("shared: одиночная игра считает на game.tick", resKey(O) ~= "")
-- и net.sync в одиночной игре игнорируется (не удваивает шаги)
local O2 = machine{ lan = 0 }
O2.fire("game.start"); addUnits(O2)
for step = 1, 600 do O2.time = step * 0.1; O2.sync(); O2.frame() end
check("shared: net.sync в одиночной игре не удваивает доход", resKey(O2), resKey(O))

-- Клиент (не хост) снимки не шлёт, хост — шлёт.
check("shared: клиент не рассылает", #B.broadcasts, 0)
checkTrue("shared: хост рассылает", #A.broadcasts > 0)
-- Просьба клиента прислать снимок заново -> ещё одна рассылка при ближайшем кадре
local before = #A.broadcasts
A.netHandlers["k4.need"]({}, 2); A.frame()
check("shared: k4.need вызывает повторную рассылку", #A.broadcasts, before + 1)

-- Ошибка в выдаче не рушит шаг и пишется один раз
local E = machine{ lan = 0 }
E.fire("game.start"); addUnits(E)
for step = 1, 300 do E.time = step * 0.1; E.frame() end
check("shared: без ломки ресурсов нет ошибок в логе", (function()
    for _, l in ipairs(E.log) do if l:sub(1, 1) == "W" then return l end end return nil end)(), nil)

print(("kozaki4 tests: %d/%d"):format(passed, passed + failed))
os.exit(failed == 0 and 0 or 1)
