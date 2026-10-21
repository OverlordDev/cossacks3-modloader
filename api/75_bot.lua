-- bot — ИИ-командир для модов: производство, отряды, атаки волнами, оборона, отступление.
--
-- МЕНЯЕТ МИР: только shared/server (отдаёт приказы и заказывает юнитов). В сети — только shared: решения должны
-- быть одинаковыми у всех машин (lockstep), поэтому бот
--   * считает время по игровым часам (GetGameTime), а не по стенным;
--   * тикает от события net.sync (один и тот же шаг симуляции у всех) — а если оно в этой партии не приходит,
--     от game.tick (одиночная игра);
--   * все случайности берёт из rng, засеянного партией (rng.sharedSeed), и обходит таблицы в отсортированном порядке.
--
--   -- shared.lua мода:
--   events.on("game.start", function()
--       bot.attachAll{ doctrine = "balanced", difficulty = "normal" }    -- всем ИИ-игрокам партии
--       -- или одному:  bot.create(3, { doctrine = "rusher", difficulty = "hard" })
--   end)
--
--   bot.create(player, opts)       --> объект бота (opts: doctrine, difficulty, name, enemies)
--   bot.remove(player) / bot.get(player) / bot.list()
--   bot.attachAll(opts)            --> боты на всех игроков с ИИ (bai) и без человека
--   bot.doctrine("name", {...})    -- свой стиль игры (см. 76_bot_doctrines.lua — образцы и поля)
--   bot.classify("mysid", "ranged")-- роль юнита: worker, melee, ranged, cavalry, artillery, support, naval, ignore
--   bot.power("mysid", 2.5)        -- сила юнита в «бою» (для расчёта соотношения армий)
--   bot.config{ driver = "auto" }  -- "auto" | "sync" | "tick"
--   bot.dump(player)               --> текст о состоянии бота (отряды, режим, оценки) для лога
--   b:status()                     --> таблица: stance, squads, army, enemies, scores, orders
--   b:on("stance"|"wave"|"order"|"error", fn)
--
-- Режимы (stance): buildup (копим), attack (волна на цель), defend (оборона базы), retreat (отход). Решение — utility-ИИ
-- (74_utility.lua) по силе армий, угрозе базе, времени и характеру доктрины; доктрина может подменить решение функцией
-- decide(bot, ctx) или добавить дерево поведения tree (73_bt.lua), которое тикает после решения.
--
-- Что бот НЕ умеет (честно): отправлять крестьян добывать ресурсы (у orders нет приказа gather — игра сама),
-- осады стен, морские бои, лечение, способности. Строительство — через buildings.build (сайт подбирается
-- спиралью вокруг базы по canPlace). Всё это в игре не проверялось.

bot = {}

local Bot = {}
Bot.__index = Bot

local bots = {}           -- [player] = Bot
local order = {}          -- индексы игроков по возрастанию — для детерминированного обхода
local state = { driver = nil, forcedDriver = "auto", syncSeen = 0, tickSeen = 0, lastStep = -1e9, started = false,
                subs = {}, seed = nil, stepEvery = 0.5 }

-- ═══ роли и сила юнитов ═══════════════════════════════════════════════════════════════════════════
local roleOverride = {}   -- [sid] = роль
local powerOverride = {}  -- [sid] = сила

local ROLE_PATTERNS = {
    -- порядок важен: первое совпадение побеждает
    { "worker",    { "^pea", "peasant", "worker", "^misdonkey", "^mistrader" } },
    { "naval",     { "battleship", "frigate", "galley", "xebec", "yacht", "chaika", "ferry", "fishboat", "roundshier" } },
    { "support",   { "^officer", "^drummer", "^bagpiper", "^priest", "^padre", "^pope", "^mullah", "^hetman", "flagman",
                     "^misgeneral", "^serdiuk" } },
    { "artillery", { "cannon", "howitzer", "mortar", "multicannon", "framegun", "catapult", "ballista" } },
    { "cavalry",   { "dragoon", "hussar", "reiter", "cuirassier", "lightcavalry", "mameluke", "tatar", "sipahi",
                     "vityaz", "guardcavalry", "lancer", "hackapell", "raider", "horse", "cavalry" } },
    { "ranged",    { "musket", "grenadier", "archer", "strelet", "jager", "chasseur", "gauduk", "croat", "pandur",
                     "jannisary", "lightinfantry", "cossackregister", "rifle", "arquebus", "crossbow" } },
    { "melee",     { "pikeman", "swordsman", "highlander", "cossackdon", "cossacksich", "spakh", "halberd", "sword" } },
}

local POWER_BY_ROLE = { melee = 1.0, ranged = 1.2, cavalry = 1.7, artillery = 3.0, worker = 0.15, support = 0.2,
                        naval = 0.0, ignore = 0.0 }

function bot.classify(sid, role)
    if role ~= nil then
        roleOverride[sid] = role
        return role
    end
    local r = roleOverride[sid]
    if r then return r end
    local lower = tostring(sid or ""):lower()
    for _, entry in ipairs(ROLE_PATTERNS) do
        for _, pat in ipairs(entry[2]) do
            if lower:find(pat) then return entry[1] end
        end
    end
    return "melee" -- неизвестный боевой юнит считаем пехотой
end

function bot.power(sid, value)
    if value ~= nil then powerOverride[sid] = value return value end
    return powerOverride[sid] or POWER_BY_ROLE[bot.classify(sid)] or 1.0
end

local MILITARY = { melee = true, ranged = true, cavalry = true, artillery = true }
function bot.isMilitary(role) return MILITARY[role] == true end

-- ═══ мир: адаптер между ботом и игрой ═════════════════════════════════════════════════════════════
-- Бот не зовёт игру напрямую, а работает через bot.world. Настоящий адаптер ниже строится на api модлоадера;
-- в тестах (tools/api_test/bot_test.lua) подставляется симулятор мини-RTS. Свой адаптер: bot.setWorld{...}.
local W = {}
bot.world = W

local function safe(fn, ...)
    local ok, a, b, c = pcall(fn, ...)
    if ok then return a, b, c end
    return nil, nil, tostring(a)
end

function W.time()
    local nat = rawget(_ENV, "native")
    if type(nat) == "table" and type(nat.GetGameTime) == "function" then
        local ok, v = pcall(nat.GetGameTime)
        if ok and type(v) == "number" then return v end
    end
    local sch = rawget(_ENV, "scheduler")
    if type(sch) == "table" and type(sch.now) == "function" then return sch.now() end
    return 0
end

function W.players()
    local out = {}
    for _, p in ipairs(players.list()) do
        out[#out + 1] = { index = p.index, team = p.team, ai = p.bai and true or false, human = p.bhuman and true or false,
                          name = p.name }
    end
    table.sort(out, function(a, b) return a.index < b.index end)
    return out
end

function W.resources(i)
    return players.resources(i)
end

-- Объекты игрока: { units = { {h,sid,x,z,hp}... }, buildings = { {h,sid,x,z,hp,maxhp,built,queue}... } }
function W.objects(i)
    local units = {}
    for _, r in ipairs(query.scan({ player = i, building = false })) do
        units[#units + 1] = { h = r.handle, sid = r.sid or "?", x = r.x, z = r.z, hp = r.hp }
    end
    local blds = {}
    for _, b in ipairs(buildings.list(i)) do
        blds[#blds + 1] = { h = b.handle, sid = b.sid, x = b.x, z = b.z, hp = b.hp, maxhp = b.maxhp, built = b.built,
                            queue = b.queue }
    end
    return { units = units, buildings = blds }
end

-- Что здание может заказать сейчас: { {sid, available, price = {food, wood, stone, gold, iron, coal}} ... }
function W.produceInfo(buildingHandle)
    local info = buildings.info(buildingHandle)
    local out = {}
    for _, p in ipairs(info.produce or {}) do
        out[#out + 1] = { sid = p.sid, available = p.available and true or false, price = p.price or {} }
    end
    return out
end

function W.produce(buildingHandle, sid, n) buildings.produce(buildingHandle, sid, n) return true end
function W.canPlace(i, sid, x, z) return buildings.canPlace(sid, x, z, i) end
function W.build(i, sid, x, z, workers)
    return buildings.build(sid, x, z, { player = i, workers = workers })
end

function W.order(units, kind, x, z, target)
    if kind == "move" then orders.move(units, x, z)
    elseif kind == "attackMove" then orders.attackMove(units, x, z)
    elseif kind == "attack" then orders.attack(units, target)
    elseif kind == "guard" then orders.guard(units, target)
    elseif kind == "stop" then orders.cancel(units)
    end
end

function W.rng(name)
    local seed = state.seed
    if seed == nil then seed = rng.sharedSeed("bot") end
    local h = 1469598103934665603
    for k = 1, #name do h = (h ~ name:byte(k)) * 1099511628211 end
    return rng.new(seed ~ h)
end

function W.log(level, msg)
    local l = rawget(_ENV, "log")
    if type(l) == "table" and type(l[level]) == "function" then pcall(l[level], msg) end
end

-- Подменить мир целиком (тесты, свои движки): недостающие функции остаются прежними.
function bot.setWorld(world)
    for k, v in pairs(world) do W[k] = v end
end

-- ═══ уровни сложности ═════════════════════════════════════════════════════════════════════════════
bot.difficulties = {
    easy   = { thinkEvery = 3.0, orderBudget = 16, mistakes = 0.25, knowledge = "sight", sightR = 70, armyScale = 0.6,
               attackDelay = 120, reaction = 4.0 },
    normal = { thinkEvery = 2.0, orderBudget = 30, mistakes = 0.10, knowledge = "sight", sightR = 90, armyScale = 1.0,
               attackDelay = 0, reaction = 2.0 },
    hard   = { thinkEvery = 1.0, orderBudget = 50, mistakes = 0.03, knowledge = "perfect", sightR = 120, armyScale = 1.3,
               attackDelay = -30, reaction = 1.0 },
    insane = { thinkEvery = 0.75, orderBudget = 80, mistakes = 0.0, knowledge = "perfect", sightR = 150, armyScale = 1.6,
               attackDelay = -60, reaction = 0.5, aggressionBonus = 0.15 },
}

-- ═══ вспомогательное ══════════════════════════════════════════════════════════════════════════════
local function dist(ax, az, bx, bz)
    local dx, dz = ax - bx, az - bz
    return math.sqrt(dx * dx + dz * dz)
end

local function sortedKeys(t)
    local keys = {}
    for k in pairs(t) do keys[#keys + 1] = k end
    table.sort(keys)
    return keys
end

local function clamp(v, lo, hi) if v < lo then return lo elseif v > hi then return hi end return v end

-- Простая сетка для быстрых запросов «есть ли рядом»: ячейка = cell, ключ = ix * 100003 + iz.
local function gridOf(points, cell)
    local g = { cell = cell, cells = {} }
    for _, p in ipairs(points) do
        local ix, iz = math.floor(p.x / cell), math.floor(p.z / cell)
        local key = ix * 100003 + iz
        local list = g.cells[key]
        if not list then list = {}; g.cells[key] = list end
        list[#list + 1] = p
    end
    return g
end

local function nearAny(g, x, z, r)
    local ix, iz = math.floor(x / g.cell), math.floor(z / g.cell)
    local span = math.ceil(r / g.cell)
    for dx = -span, span do
        for dz = -span, span do
            local list = g.cells[(ix + dx) * 100003 + (iz + dz)]
            if list then
                for _, p in ipairs(list) do
                    if dist(p.x, p.z, x, z) <= r then return true end
                end
            end
        end
    end
    return false
end

local function centerOf(list)
    local n, sx, sz = 0, 0, 0
    for _, u in ipairs(list) do sx, sz, n = sx + u.x, sz + u.z, n + 1 end
    if n == 0 then return nil end
    return sx / n, sz / n
end

-- ═══ создание бота ═════════════════════════════════════════════════════════════════════════════════
local function copyTable(t)
    local c = {}
    for k, v in pairs(t) do c[k] = v end
    return c
end

function bot.create(player, opts)
    -- бот отдаёт приказы и заказывает юнитов — это правка мира, только server/shared
    if not game.exec then error("bot.create: only server/shared scripts can run a bot", 2) end
    opts = opts or {}
    player = math.tointeger(tonumber(player))
    if not player or player < 0 or player > 15 then error("bot.create: player must be 0..15", 2) end
    if bots[player] then bot.remove(player) end
    local docName = opts.doctrine or "balanced"
    local doctrine = type(docName) == "table" and docName or bot.doctrines[docName]
    if not doctrine then
        error("bot.create: unknown doctrine '" .. tostring(docName) .. "' (known: " .. table.concat(bot.doctrineNames(), ", ") .. ")", 2)
    end
    local diffName = opts.difficulty or "normal"
    local diff = type(diffName) == "table" and diffName or bot.difficulties[diffName]
    if not diff then
        error("bot.create: unknown difficulty '" .. tostring(diffName) .. "' (easy, normal, hard, insane)", 2)
    end
    local b = setmetatable({
        player = player, name = opts.name or ("bot" .. player), doctrine = doctrine, diff = diff,
        doctrineName = type(docName) == "string" and docName or (doctrine.name or "custom"),
        stance = "buildup", stanceSince = 0, nextThink = 0, squads = {}, nextSquad = 1, errors = 0, disabled = false,
        know = { enemies = {}, scanned = {} }, hooks = {}, ordersIssued = 0, pending = {}, scores = {}, log = {},
        rng = W.rng("bot" .. player), stats = { waves = 0, kills = 0, lost = 0, thinks = 0 },
        site = { failed = {} }, buildState = {}, targetPlayer = nil, target = nil, ctx = nil,
        enemiesFilter = opts.enemies,
    }, Bot)
    b.ctx = { bot = b, bb = {}, rng = b.rng, now = function() return b.t or W.time() end }
    bots[player] = b
    order = sortedKeys(bots)
    bot.start()
    return b
end

function bot.remove(player)
    bots[player] = nil
    order = sortedKeys(bots)
end

function bot.get(player) return bots[player] end

function bot.list()
    local out = {}
    for _, i in ipairs(order) do out[#out + 1] = bots[i] end
    return out
end

function bot.config(t)
    if t.driver then
        if t.driver ~= "auto" and t.driver ~= "sync" and t.driver ~= "tick" then
            error("bot.config: driver must be 'auto', 'sync' or 'tick'", 2)
        end
        state.forcedDriver = t.driver
        state.driver = t.driver ~= "auto" and t.driver or nil
    end
    if t.seed ~= nil then state.seed = t.seed end
    if t.stepEvery then state.stepEvery = t.stepEvery end
    return { driver = state.driver or state.forcedDriver, stepEvery = state.stepEvery }
end

function Bot:on(event, fn)
    if type(fn) ~= "function" then error("bot:on: pass a function", 2) end
    self.hooks[event] = self.hooks[event] or {}
    table.insert(self.hooks[event], fn)
end

function Bot:emit(event, ...)
    local list = self.hooks[event]
    if not list then return end
    for _, fn in ipairs(list) do
        local ok, err = pcall(fn, self, ...)
        if not ok then W.log("error", "bot " .. self.player .. " hook '" .. event .. "': " .. tostring(err)) end
    end
end

function Bot:note(text)
    self.log[#self.log + 1] = string.format("[%6.1f] %s", self.t or 0, text)
    while #self.log > 60 do table.remove(self.log, 1) end
end

-- ═══ восприятие ═══════════════════════════════════════════════════════════════════════════════════
local function summarize(objs, now)
    local s = { units = objs.units, buildings = objs.buildings, count = {}, military = {}, power = 0, workers = {},
                armyPower = 0 }
    for _, u in ipairs(objs.units) do
        local role = bot.classify(u.sid)
        u.role = role
        s.count[role] = (s.count[role] or 0) + 1
        local p = bot.power(u.sid)
        u.power = p
        s.power = s.power + p
        if MILITARY[role] then
            s.military[#s.military + 1] = u
            s.armyPower = s.armyPower + p
        elseif role == "worker" then
            s.workers[#s.workers + 1] = u
        end
    end
    table.sort(s.military, function(a, b) return a.h < b.h end)
    table.sort(s.workers, function(a, b) return a.h < b.h end)
    return s
end

function Bot:myTeam()
    for _, p in ipairs(self.players or {}) do
        if p.index == self.player then return p.team end
    end
    return nil
end

function Bot:isEnemy(p)
    if p.index == self.player then return false end
    if self.enemiesFilter then
        if type(self.enemiesFilter) == "function" then return self.enemiesFilter(p.index, p) and true or false end
        for _, e in ipairs(self.enemiesFilter) do if e == p.index then return true end end
        return false
    end
    local team = self:myTeam()
    if team ~= nil and p.team == team then return false end
    return true
end

function Bot:sense(t)
    self.players = W.players()
    local mine = summarize(W.objects(self.player), t)
    self.me = mine
    mine.res = W.resources(self.player) or {}
    -- дом: центр поселения (…cen), иначе среднее зданий; запоминаем, чтобы он не гулял при потере зданий
    local prefix, hx, hz
    for _, b in ipairs(mine.buildings) do
        local pre = b.sid:match("^(.*)cen$")
        if pre then prefix, hx, hz = pre, b.x, b.z break end
    end
    if not hx then
        local cx, cz = centerOf(mine.buildings)
        if cx then hx, hz = cx, cz end
    end
    if hx then
        self.home = self.home or { x = hx, z = hz }
        if self.homeFromCenter ~= true or prefix then
            self.home.x, self.home.z = hx, hz
            self.homeFromCenter = prefix ~= nil
        end
    elseif not self.home then
        local cx, cz = centerOf(mine.units)
        if cx then self.home = { x = cx, z = cz } end
    end
    if prefix then self.prefix = prefix end
    if not self.prefix then
        local counts = {}
        for _, b in ipairs(mine.buildings) do
            local p3 = b.sid:sub(1, 3)
            counts[p3] = (counts[p3] or 0) + 1
        end
        local best, n = nil, 0
        for _, k in ipairs(sortedKeys(counts)) do
            if counts[k] > n then best, n = k, counts[k] end
        end
        self.prefix = best
    end

    -- враги
    local enemies = {}
    for _, p in ipairs(self.players) do
        if self:isEnemy(p) then
            local cached = self.know.scanned[p.index]
            if not cached or t - cached.t >= (self.diff.scanEvery or 3.0) then
                local objs = W.objects(p.index)
                local sum = summarize(objs, t)
                sum.t = t
                cached = sum
                self.know.scanned[p.index] = cached
            end
            enemies[#enemies + 1] = { index = p.index, sum = cached, team = p.team }
        end
    end
    -- кто ещё жив: есть здания или бойцы
    local alive = {}
    for _, e in ipairs(enemies) do
        if #e.sum.buildings > 0 or #e.sum.military > 0 or #e.sum.workers > 0 then alive[#alive + 1] = e end
    end
    self.enemies = alive

    -- что видим: в режиме "sight" враги за пределами зрения своих объектов неизвестны
    local known = { units = {}, buildings = {} }
    local sightG
    local sightR = self.diff.sightR or 90
    if self.diff.knowledge == "sight" then
        local pts = {}
        for _, u in ipairs(mine.units) do pts[#pts + 1] = u end
        for _, b in ipairs(mine.buildings) do pts[#pts + 1] = b end
        sightG = gridOf(pts, math.max(30, sightR))
    end
    -- здания, раз замеченные, помним, пока они есть в свежем скане владельца; разрушенные забываются
    local memory = self.know.memory or {}
    self.know.memory = memory
    local alive_h = {}
    for _, e in ipairs(alive) do
        for _, u in ipairs(e.sum.military) do
            if not sightG or nearAny(sightG, u.x, u.z, sightR) then
                known.units[#known.units + 1] = { h = u.h, x = u.x, z = u.z, power = u.power, role = u.role, pl = e.index }
            end
        end
        for _, b in ipairs(e.sum.buildings) do
            alive_h[b.h] = true
            if not sightG or nearAny(sightG, b.x, b.z, sightR) then
                memory[b.h] = { h = b.h, x = b.x, z = b.z, sid = b.sid, pl = e.index, seen = t }
            end
        end
    end
    for _, key in ipairs(sortedKeys(memory)) do
        if alive_h[key] then
            known.buildings[#known.buildings + 1] = memory[key]
        else
            memory[key] = nil
        end
    end
    table.sort(known.units, function(a, b) return a.h < b.h end)
    self.known = known
end

-- ═══ отряды ═══════════════════════════════════════════════════════════════════════════════════════
function Bot:updateSquads(t)
    local alive = {}
    for _, u in ipairs(self.me.military) do alive[u.h] = u end
    local assigned = {}
    -- уцелевшие в отрядах
    for _, sq in ipairs(self.squads) do
        local keep = {}
        for _, h in ipairs(sq.units) do
            local u = alive[h]
            if u then
                keep[#keep + 1] = h
                assigned[h] = true
            else
                self.stats.lost = self.stats.lost + 1
            end
        end
        sq.units = keep
    end
    -- пустые отряды расформировываем
    local squads = {}
    for _, sq in ipairs(self.squads) do
        if #sq.units > 0 then squads[#squads + 1] = sq end
    end
    self.squads = squads
    -- новичков — в отряд с наименьшим составом, пока есть место
    local cap = self.doctrine.squadSize or 12
    for _, u in ipairs(self.me.military) do
        if not assigned[u.h] then
            local target
            for _, sq in ipairs(self.squads) do
                if #sq.units < cap and (not target or #sq.units < #target.units) then target = sq end
            end
            if not target then
                target = { id = self.nextSquad, units = {}, state = "rally", since = t, x = 0, z = 0 }
                self.nextSquad = self.nextSquad + 1
                self.squads[#self.squads + 1] = target
            end
            target.units[#target.units + 1] = u.h
            assigned[u.h] = true
        end
    end
    -- положение отрядов
    for _, sq in ipairs(self.squads) do
        local pts = {}
        for _, h in ipairs(sq.units) do pts[#pts + 1] = alive[h] end
        sq.x, sq.z = centerOf(pts)
        sq.x = sq.x or 0
        sq.z = sq.z or 0
        sq.power = 0
        for _, u in ipairs(pts) do sq.power = sq.power + u.power end
    end
end

-- ═══ оценка обстановки и решение ═════════════════════════════════════════════════════════════════
function Bot:armyNear(x, z, r)
    local p = 0
    for _, sq in ipairs(self.squads) do
        if dist(sq.x, sq.z, x, z) <= r then p = p + sq.power end
    end
    return p
end

function Bot:nearestEnemyBuilding(x, z)
    local best, bd
    for _, b in ipairs(self.known.buildings) do
        local d = dist(b.x, b.z, x, z)
        if not bd or d < bd then best, bd = b, d end
    end
    return best, bd
end

function Bot:pickTarget(t)
    if not self.home then return nil end
    -- цель — вражеский игрок: ближайший по базе (или слабейший, если так велит доктрина)
    local candidates = {}
    for _, e in ipairs(self.enemies) do
        local bx, bz = centerOf(e.sum.buildings)
        if bx then
            candidates[#candidates + 1] = { index = e.index, x = bx, z = bz, d = dist(bx, bz, self.home.x, self.home.z),
                                            power = e.sum.armyPower }
        end
    end
    if #candidates == 0 then return nil end
    local mode = self.doctrine.targetPick or "nearest"
    table.sort(candidates, function(a, b)
        if mode == "weakest" and a.power ~= b.power then return a.power < b.power end
        if a.d ~= b.d then return a.d < b.d end
        return a.index < b.index
    end)
    local pick = candidates[1]
    self.targetPlayer = pick.index
    -- цель на карте: ближайшее к нашей армии здание этого игрока, центр поселения — в последнюю очередь
    local ax, az = self.home.x, self.home.z
    if #self.squads > 0 then
        local pts = {}
        for _, sq in ipairs(self.squads) do pts[#pts + 1] = sq end
        ax, az = centerOf(pts)
    end
    local best, bd
    for _, b in ipairs(self.known.buildings) do
        if b.pl == pick.index then
            local d = dist(b.x, b.z, ax, az)
            if b.sid:match("cen$") then d = d + 60 end -- центр бьём, когда окраины зачищены
            if not bd or d < bd then best, bd = b, d end
        end
    end
    if best then return { x = best.x, z = best.z, h = best.h, pl = pick.index } end
    return { x = pick.x, z = pick.z, pl = pick.index }
end

function Bot:evaluate(t)
    local d, diff = self.doctrine, self.diff
    local c = {}
    c.t = t
    c.myArmy = self.me.armyPower
    c.myCount = #self.me.military
    c.enemyArmy = 0
    for _, u in ipairs(self.known.units) do c.enemyArmy = c.enemyArmy + u.power end
    -- враг у дома
    local homeR = d.homeRadius or 90
    local hx, hz = self.home and self.home.x or 0, self.home and self.home.z or 0
    local nearP, tx, tz, tn = 0, 0, 0, 0
    for _, u in ipairs(self.known.units) do
        if self.home and dist(u.x, u.z, hx, hz) <= homeR then
            nearP = nearP + u.power
            tx, tz, tn = tx + u.x, tz + u.z, tn + 1
        end
    end
    c.enemyNearHome = nearP
    c.threatPoint = tn > 0 and { x = tx / tn, z = tz / tn } or nil
    c.homeArmy = self:armyNear(hx, hz, homeR * 1.4)
    c.homeThreat = nearP > 0 and clamp(nearP / math.max(1, nearP + c.homeArmy), 0, 1) or 0
    -- соотношение сил: наша армия против известной вражеской (у цели, если цель выбрана)
    c.ratio = c.myArmy / math.max(1, c.enemyArmy)
    if c.enemyArmy == 0 then c.ratio = c.myArmy > 0 and 6 or 0 end
    c.ratioScaled = c.ratio / (d.attackRatio or 1.25) -- 1.0 = «ровно столько, сколько доктрина требует для атаки»
    c.waveMin = (d.waveMin or 14) + (d.waveGrowth or 4) * (t / 300)
    c.readiness = clamp(c.myCount / c.waveMin, 0, 1.5)
    c.timeOk = t >= (d.noAttackBefore or 240) + (diff.attackDelay or 0)
    c.aggression = clamp((d.aggression or 0.5) + (diff.aggressionBonus or 0), 0, 1)
    c.hasTarget = #self.known.buildings > 0 or #self.enemies > 0
    c.stance = self.stance
    return c
end

local OPTIONS
local function buildOptions()
    local U = utility
    local function ratioCurve(c) return c.ratio end
    OPTIONS = {
        U.option("attack", {
            U.consider(function(c) return c.ratioScaled end, U.curve.logistic(5, 1.0)),
            U.consider(function(c) return c.readiness end, U.curve.quadratic(1.5, 0.5, 1.0)),
            U.consider(function(c) return c.homeThreat end, U.curve.inverse(0, 0.6)),
            U.consider(function(c) return c.aggression end, U.curve.linear(0, 1), 0.5),
        }, { weight = 1.2, available = function(c) return c.timeOk and c.hasTarget and c.myCount > 0 end }),
        U.option("defend", {
            -- враг на своей территории: достаточно нескольких бойцов, чтобы войска пошли навстречу
            U.consider(function(c) return c.enemyNearHome end, U.curve.linear(0, 4)),
        }, { weight = 1.5, available = function(c) return c.enemyNearHome > 0 end }),
        U.option("buildup", {
            U.consider(function(c) return c.readiness end, U.curve.inverse(0.2, 1.3)),
        }, { weight = 0.9, bonus = 0.12 }),
    }
end

function Bot:decide(t)
    if not OPTIONS then buildOptions() end
    local c = self:evaluate(t)
    self.cx = c
    local d = self.doctrine
    local newStance
    if type(d.decide) == "function" then
        local ok, s = pcall(d.decide, self, c)
        if ok and s then newStance = s end
    end
    if not newStance then
        local best, score, scores = utility.choose(OPTIONS, c, { current = self.stance == "retreat" and "buildup" or self.stance,
                                                                 inertia = 0.12 })
        self.scores = scores
        newStance = best.name
        -- отступление: во время атаки соотношение рухнуло
        if self.stance == "attack" and c.enemyArmy > 0 and c.ratio < (d.retreatRatio or 0.6) then
            newStance = "retreat"
        end
        if self.stance == "retreat" and t - self.stanceSince < (d.retreatHold or 20) then
            newStance = "retreat"
        end
        -- ошибки слабого ИИ: иногда не меняет решение вовремя
        if newStance ~= self.stance and self.rng:nextFloat() < (self.diff.mistakes or 0) then
            newStance = self.stance
        end
        -- реакция: переход в атаку — не сразу, а через время «реакции» после того, как стало выгодно
        if newStance == "attack" and self.stance ~= "attack" then
            self.attackWant = self.attackWant or t
            if t - self.attackWant < (self.diff.reaction or 0) then newStance = self.stance end
        else
            self.attackWant = nil
        end
    end
    if newStance ~= self.stance then
        local old = self.stance
        self.stance, self.stanceSince = newStance, t
        self:note(string.format("stance %s -> %s (ratio %.2f, ready %.2f, threat %.2f)", old, newStance, c.ratio, c.readiness, c.homeThreat))
        if newStance == "attack" then self.stats.waves = self.stats.waves + 1 self:emit("wave", self.stats.waves) end
        self:emit("stance", newStance, old)
    end
end

-- ═══ приказы с бюджетом ═══════════════════════════════════════════════════════════════════════════
function Bot:queueOrder(units, kind, x, z, target)
    if #units == 0 then return end
    local copy = {}
    for i, h in ipairs(units) do copy[i] = h end
    self.pending[#self.pending + 1] = { units = copy, kind = kind, x = x, z = z, target = target }
end

function Bot:flushOrders()
    local budget = self.diff.orderBudget or 30
    while #self.pending > 0 and budget > 0 do
        local o = self.pending[1]
        local take = {}
        while #o.units > 0 and #take < budget do take[#take + 1] = table.remove(o.units, 1) end
        local ok, err = pcall(W.order, take, o.kind, o.x, o.z, o.target)
        if ok then
            self.ordersIssued = self.ordersIssued + #take
            self:emit("order", o.kind, #take, o.x, o.z)
        else
            self:note("order failed: " .. tostring(err))
        end
        budget = budget - #take
        if #o.units == 0 then table.remove(self.pending, 1) end
    end
end

local function needsOrder(sq, kind, x, z, t, again)
    if sq.lastKind ~= kind then return true end
    if not sq.lastX or dist(sq.lastX, sq.lastZ, x, z) > 8 then return true end
    return t - (sq.lastT or -1e9) >= again
end

function Bot:ordSquad(sq, kind, x, z, t, again)
    if needsOrder(sq, kind, x, z, t, again or 8) then
        self:queueOrder(sq.units, kind, x, z)
        sq.lastKind, sq.lastX, sq.lastZ, sq.lastT = kind, x, z, t
    end
end

-- ═══ тактика по режимам ═══════════════════════════════════════════════════════════════════════════
-- Общая цель бота: ближайшая/слабейшая вражеская постройка. Держится retarget секунд, пока цель известна.
function Bot:updateGoal(t)
    local cur = self.goal
    if cur and cur.h and t < (self.goalUntil or 0) then
        for _, b in ipairs(self.known.buildings) do
            if b.h == cur.h then return end
        end
    end
    self.goal = self:pickTarget(t)
    self.goalUntil = t + (self.doctrine.retarget or 25)
end

-- Точка сбора: у дома в сторону цели.
function Bot:rallyPoint()
    if not self.home then return nil end
    local tgt = self.goal
    if not tgt then return self.home.x, self.home.z end
    local dx, dz = tgt.x - self.home.x, tgt.z - self.home.z
    local len = math.sqrt(dx * dx + dz * dz)
    if len < 1 then return self.home.x, self.home.z end
    local r = self.doctrine.rallyDist or 45
    return self.home.x + dx / len * r, self.home.z + dz / len * r
end

function Bot:gatherSquad(sq, t)
    local rx, rz = self:rallyPoint()
    if not rx then return end
    sq.state = "rally"
    if dist(sq.x, sq.z, rx, rz) > 28 then self:ordSquad(sq, "move", rx, rz, t, 15) end
end

function Bot:micro(t)
    local c = self.cx
    if not self.home or #self.squads == 0 then return end
    local stance = self.stance
    self:updateGoal(t)
    if stance == "attack" then
        local tgt = self.goal
        if not tgt then
            for _, sq in ipairs(self.squads) do self:gatherSquad(sq, t) end
            return
        end
        local need = self.doctrine.minSquad or 4
        for _, sq in ipairs(self.squads) do
            -- маленький отряд не посылаем в одиночку: собирается у дома, пока не пополнится
            if #sq.units >= need or #self.squads == 1 then
                sq.state = "attack"
                self:ordSquad(sq, "attackMove", tgt.x, tgt.z, t, 10)
            else
                self:gatherSquad(sq, t)
            end
        end
    elseif stance == "defend" then
        local p = c.threatPoint or self.home
        for _, sq in ipairs(self.squads) do
            sq.state = "defend"
            self:ordSquad(sq, "attackMove", p.x, p.z, t, 6)
        end
    elseif stance == "retreat" then
        for _, sq in ipairs(self.squads) do
            sq.state = "retreat"
            self:ordSquad(sq, "move", self.home.x, self.home.z, t, 12)
        end
    else
        for _, sq in ipairs(self.squads) do self:gatherSquad(sq, t) end
    end
end

-- ═══ макро: производство и стройка ═════════════════════════════════════════════════════════════════
local RES = { "food", "wood", "stone", "gold", "iron", "coal" }

local function priceOf(item)
    local p = item.price or {}
    -- price может быть массивом (еда, дерево, камень, золото, железо, уголь) или таблицей с именами
    local out = {}
    for i, name in ipairs(RES) do out[name] = tonumber(p[name]) or tonumber(p[i]) or 0 end
    return out
end

local function canAfford(res, price, reserve)
    for _, name in ipairs(RES) do
        if (res[name] or 0) - (reserve and reserve[name] or 0) < (price[name] or 0) then return false end
    end
    return true
end

local function pay(res, price)
    for _, name in ipairs(RES) do res[name] = (res[name] or 0) - (price[name] or 0) end
end

function Bot:produceTable(b, t)
    local cache = self.prodCache or {}
    self.prodCache = cache
    local entry = cache[b.sid]
    if not entry or t - entry.t > 12 then
        local list = safe(W.produceInfo, b.h)
        if list == nil then
            -- запрос не удался (здание только что исчезло): держим прошлое, но не бесконечно
            if entry then entry.t = t - 6 return entry.list end
            return {}
        end
        entry = { t = t, list = list }
        cache[b.sid] = entry
    end
    return entry.list
end

function Bot:macro(t)
    local d, diff = self.doctrine, self.diff
    local res = copyTable(self.me.res)
    local me = self.me
    local scale = diff.armyScale or 1
    -- сколько нужно
    local wantWorkers = math.floor((type(d.workers) == "function" and d.workers(t) or d.workers or 16))
    local wantArmy = math.floor((type(d.armyTarget) == "function" and d.armyTarget(t) or d.armyTarget or 40) * scale)
    local haveArmy = #me.military
    -- в очереди сейчас (чтобы не перезаказывать): учитываем queue зданий грубо как заказанные единицы
    local queued = 0
    for _, b in ipairs(me.buildings) do queued = queued + (b.queue or 0) end

    -- 1) сначала порядок строительства
    self:buildOrderStep(t, res)

    -- 2) производство
    local comp = d.composition or { melee = 1, ranged = 1 }
    local totalW = 0
    for _, role in ipairs(sortedKeys(comp)) do totalW = totalW + comp[role] end
    local roleHave = {}
    for role, n in pairs(me.count) do roleHave[role] = n end
    local maxQueue = d.maxQueue or 2
    local batch = d.batch or 3
    local issued = 0
    local budget = d.productionPerThink or 3
    local reserve = self.buildReserve or {}

    local function bestForRole(role, b, list)
        local best, bestPrice
        for _, item in ipairs(list) do
            if item.available and bot.classify(item.sid) == role then
                local pr = priceOf(item)
                if canAfford(res, pr, reserve) then
                    local power = bot.power(item.sid)
                    -- сильнейшего за свою цену: берём дороже, если денег хватает с запасом
                    local score = power
                    if not best or score > best.score then best, bestPrice = { item = item, score = score }, pr end
                end
            end
        end
        return best and best.item, bestPrice
    end

    -- кандидаты-здания: достроены и очередь короткая
    local prod = {}
    for _, b in ipairs(me.buildings) do
        if b.built ~= false and (b.queue or 0) < maxQueue then prod[#prod + 1] = b end
    end
    table.sort(prod, function(a, b)
        if (a.queue or 0) ~= (b.queue or 0) then return (a.queue or 0) < (b.queue or 0) end
        return a.h < b.h
    end)

    for _, b in ipairs(prod) do
        if issued >= budget then break end
        local list = self:produceTable(b, t)
        if #list > 0 then
            -- что нужнее всего этому зданию: рабочие или роль с наибольшим дефицитом
            local choice, choicePrice, role
            if (roleHave.worker or 0) < wantWorkers then
                local item, pr = bestForRole("worker", b, list)
                if item then choice, choicePrice, role = item, pr, "worker" end
            end
            if not choice and haveArmy + queued < wantArmy then
                local bestDeficit = -1e9
                for _, r in ipairs(sortedKeys(comp)) do
                    local target = comp[r] / totalW * wantArmy
                    local deficit = target - (roleHave[r] or 0)
                    if deficit > bestDeficit then
                        local item, pr = bestForRole(r, b, list)
                        if item then bestDeficit, choice, choicePrice, role = deficit, item, pr, r end
                    end
                end
            end
            if choice then
                local n = batch
                -- не больше, чем на сколько хватает денег и мест в армии
                local affordable = 0
                local tmp = copyTable(res)
                while affordable < n and canAfford(tmp, choicePrice, reserve) do
                    pay(tmp, choicePrice)
                    affordable = affordable + 1
                end
                if role ~= "worker" then n = math.min(affordable, math.max(1, wantArmy - haveArmy - queued)) else n = math.min(affordable, wantWorkers - (roleHave.worker or 0)) end
                if n > 0 then
                    local ok, err = pcall(W.produce, b.h, choice.sid, n)
                    if ok then
                        for _ = 1, n do pay(res, choicePrice) end
                        roleHave[role] = (roleHave[role] or 0) + n
                        queued = queued + n
                        issued = issued + 1
                        b.queue = (b.queue or 0) + 1
                    else
                        self:note("produce failed: " .. tostring(err))
                    end
                end
            end
        end
    end
end

-- Порядок строительства из доктрины: каждый шаг { building = "bar" (суффикс) или sid = "…", count = n, when = fn(bot, t) }.
function Bot:buildOrderStep(t, res)
    local steps = self.doctrine.build
    if not steps then return end
    local me = self.me
    local have = {}
    for _, b in ipairs(me.buildings) do have[b.sid] = (have[b.sid] or 0) + 1 end
    self.buildReserve = nil
    for i, step in ipairs(steps) do
        local sid = step.sid or (self.prefix and step.building and (self.prefix .. step.building))
        if sid then
            local want = step.count or 1
            local ok = true
            if step.when then
                local okc, v = pcall(step.when, self, t)
                ok = okc and v
            end
            if ok and (have[sid] or 0) < want then
                -- резервируем деньги под это здание, чтобы армия не съела всё
                if step.reserve then self.buildReserve = step.reserve end
                local pending = self.buildState[sid]
                if pending and t - pending.t < (step.retry or 25) then
                    return -- стройка заказана недавно: ждём
                end
                self:tryBuild(sid, t, step)
                return -- один шаг за раз
            end
        end
    end
end

function Bot:findSite(sid, t)
    if not self.home then return nil end
    local failed = self.site.failed
    local tries = 0
    local limit = self.doctrine.siteTries or 8
    local ang0 = self.rng:nextFloat() * math.pi * 2
    local ringStep = self.doctrine.siteRing or 14
    for ring = 1, 8 do
        local r = ring * ringStep
        local steps = 6 + ring * 2
        for k = 0, steps - 1 do
            local a = ang0 + k / steps * math.pi * 2
            local x, z = math.floor(self.home.x + math.cos(a) * r), math.floor(self.home.z + math.sin(a) * r)
            local key = sid .. ":" .. math.floor(x / 6) .. ":" .. math.floor(z / 6)
            if not failed[key] or t - failed[key] > 60 then
                tries = tries + 1
                local ok, can = pcall(W.canPlace, self.player, sid, x, z)
                if ok and can then return x, z end
                failed[key] = t
                if tries >= limit then return nil end
            end
        end
    end
    return nil
end

function Bot:tryBuild(sid, t, step)
    local x, z = self:findSite(sid, t)
    if not x then
        self:note("no site for " .. sid)
        self.buildState[sid] = { t = t - (step.retry or 25) + 5 }
        return
    end
    -- строители: до трёх ближайших рабочих
    local workers = {}
    local ws = {}
    for _, w in ipairs(self.me.workers) do ws[#ws + 1] = w end
    table.sort(ws, function(a, b)
        local da, db = dist(a.x, a.z, x, z), dist(b.x, b.z, x, z)
        if da ~= db then return da < db end
        return a.h < b.h
    end)
    for i = 1, math.min(3, #ws) do workers[#workers + 1] = ws[i].h end
    local ok, h, err = pcall(W.build, self.player, sid, x, z, workers)
    if ok and h then
        self.buildState[sid] = { t = t, h = h }
        self:note(string.format("build %s at %d,%d", sid, x, z))
    else
        self.buildState[sid] = { t = t - (step.retry or 25) + 8 }
        self:note("build " .. sid .. " failed: " .. tostring(h))
    end
end

-- ═══ мышление ═════════════════════════════════════════════════════════════════════════════════════
function Bot:thinkInner(t)
    self:sense(t)
    if not self.home then return end
    self:updateSquads(t)
    self:decide(t)
    if type(self.doctrine.tree) == "table" then
        self.ctx.cx = self.cx
        bt.tick(self.doctrine.tree, self.ctx)
    end
    if type(self.doctrine.onThink) == "function" then self.doctrine.onThink(self, self.cx) end
    self:macro(t)
    self:micro(t)
    self:flushOrders()
end

function Bot:think(t)
    if self.disabled then return end
    self.t = t
    self.stats.thinks = self.stats.thinks + 1
    local ok, err = pcall(self.thinkInner, self, t)
    if ok then
        self.errors = 0
    else
        self.errors = self.errors + 1
        self:note("error: " .. tostring(err))
        W.log("error", string.format("bot %d: %s", self.player, tostring(err)))
        self:emit("error", err)
        if self.errors >= 5 then
            self.disabled = true
            W.log("error", string.format("bot %d disabled after repeated errors", self.player))
        end
    end
    self.nextThink = t + (self.diff.thinkEvery or 2.0) + (self.player % 4) * 0.05
end

-- ═══ общий насос ═════════════════════════════════════════════════════════════════════════════════
function bot.step(t)
    t = t or W.time()
    if t - state.lastStep < state.stepEvery then return end
    state.lastStep = t
    for _, i in ipairs(order) do
        local b = bots[i]
        if b and not b.disabled and t >= b.nextThink then b:think(t) end
    end
end

local function inGame()
    local g = rawget(_ENV, "game")
    return type(g) == "table" and type(g.isInGame) == "function" and g.isInGame()
end

local function pump(source)
    if next(bots) == nil or not inGame() then return end
    if state.driver == nil then
        if source == "sync" then
            state.syncSeen = state.syncSeen + 1
            if state.syncSeen >= 3 then state.driver = "sync" end
        else
            state.tickSeen = state.tickSeen + 1
            -- sync не пришёл за первые тики — партия без lockstep-событий (одиночная)
            if state.tickSeen >= 200 and state.syncSeen == 0 then state.driver = "tick" end
        end
    end
    if state.driver == source then bot.step() end
end

function bot.start()
    if state.started then return end
    state.started = true
    local ev = rawget(_ENV, "events")
    if type(ev) ~= "table" or type(ev.on) ~= "function" then return end
    state.subs[#state.subs + 1] = ev.on("net.sync", function() pump("sync") end)
    state.subs[#state.subs + 1] = ev.on("game.tick", function() pump("tick") end)
    state.subs[#state.subs + 1] = ev.on("game.end", function()
        for _, i in ipairs(order) do bots[i] = nil end
        order = {}
        state.driver = state.forcedDriver ~= "auto" and state.forcedDriver or nil
        state.syncSeen, state.tickSeen, state.lastStep = 0, 0, -1e9
    end)
end

function bot.stop()
    local ev = rawget(_ENV, "events")
    if type(ev) == "table" and type(ev.off) == "function" then
        for _, id in ipairs(state.subs) do pcall(ev.off, id) end
    end
    state.subs, state.started = {}, false
    bots, order = {}, {}
end

-- Боты на всех ИИ-игроков партии (bai и не человек).
function bot.attachAll(opts)
    if not game.exec then error("bot.attachAll: only server/shared scripts can run bots", 2) end
    opts = opts or {}
    local created = {}
    for _, p in ipairs(W.players()) do
        if p.ai and not p.human and not bots[p.index] then
            local o = copyTable(opts)
            if type(opts.doctrine) == "table" and opts.doctrine.list then
                -- список доктрин по кругу, чтобы боты различались
                o.doctrine = opts.doctrine.list[(#created % #opts.doctrine.list) + 1]
            end
            created[#created + 1] = bot.create(p.index, o)
        end
    end
    return created
end

-- ═══ отладка ════════════════════════════════════════════════════════════════════════════════════
function Bot:status()
    local sq = {}
    for _, s in ipairs(self.squads) do
        sq[#sq + 1] = { id = s.id, n = #s.units, state = s.state, x = s.x, z = s.z, power = s.power }
    end
    local counts = {}
    for k, v in pairs(self.me and self.me.count or {}) do counts[k] = v end
    return { player = self.player, doctrine = self.doctrineName, stance = self.stance, squads = sq, counts = counts,
             army = self.me and #self.me.military or 0, enemies = #(self.enemies or {}), scores = self.scores,
             ordersIssued = self.ordersIssued, home = self.home, target = self.goal, disabled = self.disabled,
             waves = self.stats.waves, lost = self.stats.lost }
end

function bot.dump(player)
    local b = bots[player]
    if not b then return "no bot for player " .. tostring(player) end
    local s = b:status()
    local lines = { string.format("bot %d [%s] stance=%s army=%d squads=%d enemies=%d orders=%d%s", s.player, s.doctrine,
        s.stance, s.army, #s.squads, s.enemies, s.ordersIssued, s.disabled and " DISABLED" or "") }
    if s.scores and next(s.scores) then lines[#lines + 1] = "  scores: " .. utility.explain(s.scores) end
    for _, q in ipairs(s.squads) do
        lines[#lines + 1] = string.format("  squad %d: %d units, %s at %.0f,%.0f", q.id, q.n, q.state, q.x, q.z)
    end
    local from = math.max(1, #b.log - 12)
    for i = from, #b.log do lines[#lines + 1] = "  " .. b.log[i] end
    return table.concat(lines, "\n")
end

function bot.snapshot()
    local out = {}
    for _, i in ipairs(order) do out[#out + 1] = bots[i]:status() end
    return out
end

-- Сброс внутренних таблиц (для тестов).
function bot._reset()
    bots, order = {}, {}
    state.driver, state.syncSeen, state.tickSeen, state.lastStep = nil, 0, 0, -1e9
    state.forcedDriver = "auto"
end
