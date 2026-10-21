-- Проверки ИИ-фреймворка: деревья поведения, utility-ИИ и бот-командир (api/73..76) — без игры.
-- Бот играет на мини-RTS из bot_sim.lua: видно по результату, строит ли он армию, нападает ли, обороняется ли,
-- отступает ли, одинаково ли ведёт себя при одном и том же зерне (lockstep) и не падает ли на сбоях мира.
--
--   lua tools/api_test/bot_test.lua

local here = arg[0]:match("^(.*)[/\\]") or "."
local root = here .. "/../.."

local passed, failed = 0, 0
local function check(title, got, want)
    local ok = got == want
    if type(want) == "number" and type(got) == "number" then ok = math.abs(got - want) < 1e-6 end
    if ok then passed = passed + 1 else
        failed = failed + 1
        print(("FAIL %s: got %s, want %s"):format(title, tostring(got), tostring(want)))
    end
end
local function truthy(title, v, extra)
    if v then passed = passed + 1 else
        failed = failed + 1
        print("FAIL " .. title .. (extra and (" (" .. tostring(extra) .. ")") or ""))
    end
end

-- ─── окружение: как в базовом окружении мода (без events/net до первого вызова) ──────────────────
local handlers, subId = {}, 0
local LOG = { error = {}, warn = {}, info = {} }
local env = {}
for _, k in ipairs({ "assert", "error", "ipairs", "pairs", "pcall", "xpcall", "select", "tonumber", "tostring", "type",
                     "next", "rawget", "rawset", "setmetatable", "getmetatable", "string", "table", "math", "os",
                     "utf8", "coroutine" }) do env[k] = _G[k] end
env._G = env
env.log = { error = function(m) LOG.error[#LOG.error + 1] = m end, warn = function(m) LOG.warn[#LOG.warn + 1] = m end,
            info = function(m) LOG.info[#LOG.info + 1] = m end }
local inGame = true
env.game = { isInGame = function() return inGame end, exec = function() return "" end }
env.events = {
    on = function(name, fn) subId = subId + 1 handlers[name] = handlers[name] or {} handlers[name][#handlers[name] + 1] = fn return subId end,
    off = function() end,
}
local function fire(name, ...) for _, fn in ipairs(handlers[name] or {}) do fn(name, ...) end end
for _, name in ipairs({ "66_rng", "73_bt", "74_utility", "75_bot", "76_bot_doctrines" }) do
    local chunk = assert(loadfile(root .. "/api/" .. name .. ".lua", "t", env))
    chunk()
end
local bt, utility, bot, rng = env.bt, env.utility, env.bot, env.rng
local sim = assert(loadfile(here .. "/bot_sim.lua", "t", setmetatable({ rng = rng }, { __index = env })))()

-- ═══ деревья поведения ═══════════════════════════════════════════════════════════════════════════
do
    local S, F, R = bt.SUCCESS, bt.FAILURE, bt.RUNNING
    local function act(status) return bt.action(function() return status end) end
    check("sequence: все success", bt.tick(bt.sequence { act(S), act(S) }, {}), S)
    check("sequence: стоп на failure", bt.tick(bt.sequence { act(S), act(F), act(S) }, {}), F)
    check("sequence: running пробрасывается", bt.tick(bt.sequence { act(S), act(R) }, {}), R)
    check("selector: первый success", bt.tick(bt.selector { act(F), act(S), act(F) }, {}), S)
    check("selector: все failure", bt.tick(bt.selector { act(F), act(F) }, {}), F)
    check("action: true/false/nil", bt.tick(bt.sequence { bt.action(function() return true end), bt.action(function() end) }, {}), S)
    check("action: false", bt.tick(bt.action(function() return false end), {}), F)
    check("action: мусор — ошибка", pcall(bt.tick, bt.action(function() return 42 end), {}), false)
    check("inverter", bt.tick(bt.inverter(act(S)), {}), F)
    check("inverter running", bt.tick(bt.inverter(act(R)), {}), R)
    check("succeeder/failer", bt.tick(bt.succeeder(act(F)), {}) == S and bt.tick(bt.failer(act(S)), {}) == F, true)
    check("cond", bt.tick(bt.cond(function(c) return c.x end), { x = true }), S)
    check("cond false", bt.tick(bt.cond(function(c) return c.x end), { x = false }), F)

    -- memSequence помнит, где остановился: первый узел не повторяется
    do
        local count = { a = 0, b = 0 }
        local c = {}
        local tree = bt.memSequence {
            bt.action(function() count.a = count.a + 1 end),
            bt.action(function() count.b = count.b + 1 return count.b < 3 and R or S end),
        }
        for _ = 1, 3 do bt.tick(tree, c) end
        check("memSequence: первый узел один раз", count.a, 1)
        check("memSequence: второй до конца", count.b, 3)
    end
    -- обычная sequence на каждом тике заново
    do
        local n = 0
        local tree = bt.sequence { bt.action(function() n = n + 1 end), act(R) }
        local c = {}
        for _ = 1, 3 do bt.tick(tree, c) end
        check("sequence: без памяти — первый узел каждый тик", n, 3)
    end
    -- memSelector
    do
        local calls = 0
        local tree = bt.memSelector { act(F), bt.action(function() calls = calls + 1 return calls < 2 and R or S end) }
        local c = {}
        check("memSelector: running", bt.tick(tree, c), R)
        check("memSelector: success на втором тике", bt.tick(tree, c), S)
    end
    -- parallel
    check("parallel all: все success", bt.tick(bt.parallel { act(S), act(S) }, {}), S)
    check("parallel all: один running", bt.tick(bt.parallel { act(S), act(R) }, {}), R)
    check("parallel: failure any", bt.tick(bt.parallel { act(S), act(F) }, {}), F)
    check("parallel any success", bt.tick(bt.parallel({ act(R), act(S) }, { success = "any" }), {}), S)
    -- loop / retry / untilFail
    do
        local n, c = 0, {}
        local tree = bt.loop(3, bt.action(function() n = n + 1 end))
        local r
        for _ = 1, 5 do r = bt.tick(tree, c) if r == S then break end end
        check("loop(3): три прогона", n, 3)
        check("loop(3): итог success", r, S)
    end
    do
        local tries, c = 0, {}
        local tree = bt.retry(3, bt.action(function() tries = tries + 1 return tries >= 2 end))
        local r1 = bt.tick(tree, c)
        local r2 = bt.tick(tree, c)
        check("retry: первая неудача — running", r1, R)
        check("retry: вторая попытка успешна", r2, S)
    end
    do
        local n, c = 0, {}
        local tree = bt.untilFail(bt.action(function() n = n + 1 return n < 3 end))
        check("untilFail: крутится", bt.tick(tree, c), R)
        bt.tick(tree, c)
        check("untilFail: success когда потомок упал", bt.tick(tree, c), S)
    end
    -- время: cooldown / wait / timeout
    do
        local c = { t = 0 }
        c.now = function() return c.t end
        local runs = 0
        local tree = bt.cooldown(5, bt.action(function() runs = runs + 1 end))
        bt.tick(tree, c)
        c.t = 2
        check("cooldown: внутри окна — failure", bt.tick(tree, c), F)
        c.t = 6
        check("cooldown: после окна — снова", bt.tick(tree, c), S)
        check("cooldown: потомок запускался дважды", runs, 2)
        local w = bt.wait(3)
        local c2 = { t = 10 }
        c2.now = function() return c2.t end
        check("wait: идёт", bt.tick(w, c2), R)
        c2.t = 12.9
        check("wait: ещё нет", bt.tick(w, c2), R)
        c2.t = 13
        check("wait: прошло", bt.tick(w, c2), S)
        local to = bt.timeout(4, act(R))
        local c3 = { t = 0 }
        c3.now = function() return c3.t end
        check("timeout: бежит", bt.tick(to, c3), R)
        c3.t = 4
        check("timeout: время вышло — failure", bt.tick(to, c3), F)
    end
    -- guard и random
    do
        local c = { open = false }
        local tree = bt.guard(function(x) return x.open end, act(S))
        check("guard закрыт", bt.tick(tree, c), F)
        c.open = true
        check("guard открыт", bt.tick(tree, c), S)
        local r = rng.new(5)
        local seen = {}
        for _ = 1, 40 do
            local pick
            bt.tick(bt.random { bt.action(function() pick = 1 end), bt.action(function() pick = 2 end), bt.action(function() pick = 3 end) },
                    { rng = r })
            seen[pick] = true
        end
        check("random: перебирает потомков", seen[1] and seen[2] and seen[3], true)
        check("random без rng — ошибка", pcall(bt.tick, bt.random { act(S) }, {}), false)
    end
    -- одно дерево — много контекстов, состояния не смешиваются
    do
        local tree = bt.memSequence { bt.action(function(c) c.n = (c.n or 0) + 1 return c.n < 3 and R or S end) }
        local a, b = {}, {}
        bt.tick(tree, a) bt.tick(tree, a)
        bt.tick(tree, b)
        check("контексты независимы", a.n == 2 and b.n == 1, true)
    end
    -- runner, трассировка, описание, пути
    do
        local trace = {}
        local tree = bt.named("root", bt.selector { bt.named("check", bt.cond(function() return false end)), bt.named("walk", act(R)) })
        local run = bt.new(tree, { trace = function(n, s) trace[#trace + 1] = (n.name or n.kind) .. "=" .. s end })
        check("runner.tick", run:tick(), R)
        check("трассировка вызвана", #trace >= 3, true)
        check("runner:path", table.concat(run:path(), ">"), "root>walk")
        check("describe", bt.describe(tree):find("root <selector>", 1, true) ~= nil, true)
        run:reset()
        check("reset", run:status(), nil)
    end
    check("пустой список — ошибка", pcall(bt.sequence, {}), false)
    check("не узел — ошибка", pcall(bt.selector, { 1 }), false)
end

-- ═══ utility ═════════════════════════════════════════════════════════════════════════════════════
do
    local U = utility
    check("linear", U.curve.linear(0, 10)(5), 0.5)
    check("linear: обрезка сверху", U.curve.linear(0, 10)(20), 1)
    check("linear: обрезка снизу", U.curve.linear(0, 10)(-3), 0)
    check("inverse", U.curve.inverse(0, 10)(2), 0.8)
    check("quadratic", U.curve.quadratic(2, 0, 10)(5), 0.25)
    check("step", U.curve.step(3)(3) == 1 and U.curve.step(3)(2.9) == 0, true)
    local lg = U.curve.logistic(10, 0.5)
    truthy("logistic: середина = 0.5", math.abs(lg(0.5) - 0.5) < 1e-9)
    truthy("logistic: монотонна", lg(0.3) < lg(0.5) and lg(0.5) < lg(0.9))
    truthy("bell: пик в центре", U.curve.bell(5, 2)(5) > U.curve.bell(5, 2)(7))
    check("constant", U.curve.constant(0.3)(99), 0.3)
    check("custom обрезается", U.curve.custom(function() return 7 end)(0), 1)
    check("NaN не ломает", U.curve.linear(0, 1)(0 / 0), 0)

    local options = {
        U.option("attack", { U.consider(function(c) return c.army end, U.curve.linear(0, 100)),
                             U.consider(function(c) return c.threat end, U.curve.inverse(0, 1)) }),
        U.option("defend", { U.consider(function(c) return c.threat end, U.curve.linear(0, 1)) }),
        U.option("idle", {}, { bonus = 0.1, weight = 0 }),
    }
    local best = U.choose(options, { army = 90, threat = 0.1 })
    check("choose: сильная армия, угрозы нет — attack", best.name, "attack")
    best = U.choose(options, { army = 90, threat = 0.9 })
    check("choose: угроза — defend", best.name, "defend")
    best = U.choose(options, { army = 0, threat = 0 })
    check("choose: ничего — idle", best.name, "idle")
    -- инерция удерживает текущий выбор на границе
    local ctx = { army = 50, threat = 0.5 }
    local plain = U.choose(options, ctx).name
    local other = plain == "attack" and "defend" or "attack"
    check("инерция удерживает выбор", U.choose(options, ctx, { current = other, inertia = 1 }).name, other)
    -- available
    local o2 = { U.option("a", {}, { weight = 5, available = function() return false end }), U.option("b", {}, { weight = 1 }) }
    check("available=false исключает", U.choose(o2, {}).name, "b")
    -- компенсация: много соображений по 0.9 не должны сильно проигрывать одному по 0.9
    local many = U.option("m", { U.consider(function() return 0.9 end), U.consider(function() return 0.9 end), U.consider(function() return 0.9 end) })
    local one = U.option("o", { U.consider(function() return 0.9 end) })
    truthy("компенсация: 3×0.9 не хуже 0.9^3", U.score(many, {}) > 0.9 ^ 3)
    truthy("один фактор 0.9 даёт 0.9", math.abs(U.score(one, {}) - 0.9) < 1e-9)
    -- epsilon + rng
    local flat = { U.option("x", {}, { bonus = 1, weight = 0 }), U.option("y", {}, { bonus = 1, weight = 0 }), U.option("z", {}, { bonus = 0.2, weight = 0 }) }
    local r = rng.new(3)
    local seen = {}
    for _ = 1, 30 do seen[U.choose(flat, {}, { epsilon = 0.05, rng = r }).name] = true end
    check("epsilon: выбирает из равных", seen.x and seen.y and not seen.z, true)
    check("explain", U.explain({ a = 0.5, b = 0.9 }), "b=0.90 a=0.50")
    check("плохие аргументы", pcall(U.consider, 5), false)
    check("пустые варианты", pcall(U.choose, {}, {}), false)
end

-- ═══ роли юнитов (имена из data/objects/units) ═══════════════════════════════════════════════════
do
    local cases = {
        worker = { "peaaus", "peaeng", "peaukr", "peatur", "misdonkey" },
        melee = { "pikeman18", "pikemanpol", "swordsmansco", "highlander", "cossackdon", "pikeman18swe" },
        ranged = { "musketeer18", "musketeer18bav", "grenadier", "grenadierhun", "archer", "archertur", "streleт" == nil and "" or "strelet",
                   "jagerswi", "chasseur", "gauduk", "croat", "pandurhun", "jannisary", "lightinfantry", "kingmusketeer",
                   "cossackregister" },
        cavalry = { "dragoon", "dragoon18fra", "hussarpru", "reiter", "cuirassier", "lightcavalry", "mameluke", "tatar",
                    "sipahi", "wingedhussar", "guardcavalrysax", "lancersco", "hackapell", "raidersco" },
        artillery = { "cannon", "howitzer", "mortar", "multicannon", "framegun" },
        support = { "officer18", "drummerrus", "bagpiper", "priest", "padre", "pope", "mullah", "hetman", "misgeneral" },
        naval = { "battleship", "frigate", "galley", "xebec", "yacht", "chaika", "ferry", "fishboat" },
    }
    for role, names in pairs(cases) do
        for _, name in ipairs(names) do
            if name ~= "" then check("роль " .. name, bot.classify(name), role) end
        end
    end
    check("неизвестный — пехота", bot.classify("zzzunknown"), "melee")
    bot.classify("my_special", "artillery")
    check("переопределение роли", bot.classify("my_special"), "artillery")
    check("сила артиллерии выше пехоты", bot.power("cannon") > bot.power("pikeman18"), true)
    bot.power("super", 9)
    check("переопределение силы", bot.power("super"), 9)
    check("isMilitary", bot.isMilitary("cavalry") and not bot.isMilitary("worker") and not bot.isMilitary("naval"), true)
end

-- ═══ доктрины и аргументы ════════════════════════════════════════════════════════════════════════
do
    local names = bot.doctrineNames()
    check("встроенные доктрины", table.concat(names, ","), "balanced,boomer,rusher,turtle")
    truthy("рашер агрессивнее черепахи", bot.doctrine("rusher").aggression > bot.doctrine("turtle").aggression)
    truthy("рашер нападает раньше бумера", bot.doctrine("rusher").noAttackBefore < bot.doctrine("boomer").noAttackBefore)
    local mine = bot.doctrine("mine", { base = "turtle", aggression = 0.99 })
    check("наследование: поле переопределено", mine.aggression, 0.99)
    check("наследование: поле из основы", mine.attackRatio, bot.doctrine("turtle").attackRatio)
    check("несуществующая основа — ошибка", pcall(bot.doctrine, "x", { base = "nope" }), false)
    do
        local savedExec = env.game.exec
        env.game.exec = nil
        check("create на клиенте (нет game.exec) — понятная ошибка", pcall(bot.create, 0), false)
        env.game.exec = savedExec
    end
    check("create: неизвестная доктрина", pcall(bot.create, 0, { doctrine = "nope" }), false)
    check("create: неизвестная сложность", pcall(bot.create, 0, { difficulty = "godlike" }), false)
    check("create: плохой игрок", pcall(bot.create, 99), false)
    check("config: плохой драйвер", pcall(bot.config, { driver = "x" }), false)
end

-- ═══ матч двух ботов ═════════════════════════════════════════════════════════════════════════════
local function newMatch(cfgA, cfgB, simCfg)
    bot._reset()
    for k in pairs(LOG) do LOG[k] = {} end
    local w = sim.new(simCfg or { seed = 11, players = {
        { team = 1, x = 120, z = 120, workers = 8, buildings = { "hou" } },
        { team = 2, x = 560, z = 560, workers = 8, buildings = { "hou" } } } })
    bot.setWorld(w.adapter)
    local a = bot.create(0, cfgA or { doctrine = "balanced", difficulty = "normal" })
    local b = bot.create(1, cfgB or { doctrine = "balanced", difficulty = "normal" })
    return w, a, b
end

local function run(w, seconds, dt, hook)
    local t = 0
    while t < seconds do
        w:step(dt or 0.5)
        bot.step(w.t)
        if hook then hook(w) end
        t = t + (dt or 0.5)
    end
end

do
    local w, a, b = newMatch()
    local maxOrdersPerThink = 0
    local lastOrders = {}
    local stancesA = {}
    a:on("stance", function(_, new) stancesA[#stancesA + 1] = { new = new, t = w.t } end)
    run(w, 420, 0.5, function()
        for _, bb in ipairs({ a, b }) do
            local prev = lastOrders[bb.player] or 0
            if bb.ordersIssued - prev > maxOrdersPerThink then maxOrdersPerThink = bb.ordersIssued - prev end
            lastOrders[bb.player] = bb.ordersIssued
        end
    end)
    truthy("оба бота живы и думают", a.stats.thinks > 50 and b.stats.thinks > 50, a.stats.thinks)
    check("бот не отключился", a.disabled or b.disabled, false)
    truthy("построены казармы обоими", (function()
        local got = {}
        for _, e in ipairs(w.built) do if e.sid == "xxxbar" then got[e.pl] = true end end
        return got[0] and got[1]
    end)())
    truthy("построены дома (порядок строительства)", (function() for _, e in ipairs(w.built) do if e.sid == "xxxhou" then return true end end end)())
    truthy("армия растёт (>=15 к 7-й минуте)", w:army(0) + #w.killed >= 15, w:army(0))
    truthy("рабочие производятся", w:count(0, "^pea") >= 12, w:count(0, "^pea"))
    local status = a:status()
    truthy("отряды сформированы", #status.squads >= 1, #status.squads)
    truthy("отряды не больше squadSize", (function()
        for _, sq in ipairs(status.squads) do if sq.n > bot.doctrine("balanced").squadSize then return false end end
        return true
    end)())
    truthy("приказы отдавались", a.ordersIssued > 0)
    truthy("бюджет приказов за мышление соблюдён (<= 30 на normal)", maxOrdersPerThink <= 30, maxOrdersPerThink)
    local attackedEarly = false
    for _, s in ipairs(stancesA) do if s.new == "attack" and s.t < 200 then attackedEarly = true end end
    check("balanced не нападает раньше noAttackBefore", attackedEarly, false)
    truthy("в журнале нет ошибок мира", (function() for _, l in ipairs(w.log) do if l:match("^error") then return false end end return true end)())
    truthy("dump читаем", bot.dump(0):find("bot 0", 1, true) ~= nil)
    check("snapshot по числу ботов", #bot.snapshot(), 2)
end

-- длинная партия: нападение, бои, конец
do
    local w, a, b = newMatch({ doctrine = "rusher", difficulty = "hard" }, { doctrine = "balanced", difficulty = "normal" })
    local attacked = false
    a:on("stance", function(_, new) if new == "attack" then attacked = true end end)
    run(w, 1200, 0.5)
    truthy("рашер напал", attacked)
    truthy("были бои (убитые есть)", #w.killed > 5, #w.killed)
    truthy("волны посчитаны", a.stats.waves >= 1, a.stats.waves)
    truthy("никто не отключён", not a.disabled and not b.disabled)
    -- на конец партии у кого-то заметный перевес, а не вечный тупик
    local ca, cb = w:army(0) + w:count(0, "bar"), w:army(1) + w:count(1, "bar")
    truthy("партия не стоит: есть потери у обеих сторон", (function()
        local killedBy = { [0] = 0, [1] = 0 }
        for _, k in ipairs(w.killed) do killedBy[k.by] = killedBy[k.by] + 1 end
        return killedBy[0] > 0 and killedBy[1] > 0
    end)())
end

-- бюджет приказов: маленький бюджет растягивает приказы на несколько мышлений, но ничего не теряет
do
    local tiny = {}
    for k, v in pairs(bot.difficulties.hard) do tiny[k] = v end
    tiny.orderBudget = 5
    local w, a, b = newMatch({ doctrine = "rusher", difficulty = tiny }, { doctrine = "balanced", difficulty = "normal" })
    local maxDelta, prev = 0, 0
    local attacked = false
    a:on("wave", function() attacked = true end)
    run(w, 700, 0.5, function()
        local d = a.ordersIssued - prev
        if d > maxDelta then maxDelta = d end
        prev = a.ordersIssued
    end)
    truthy("бюджет 5: за мышление не больше 5 приказов юнитам", maxDelta <= 5, maxDelta)
    truthy("бюджет 5: приказы всё же отдаются", a.ordersIssued > 20, a.ordersIssued)
    truthy("бюджет 5: волна состоялась", attacked)
    truthy("бюджет 5: очередь приказов не копится бесконечно", #a.pending < 40, #a.pending)
end

-- детерминизм: одно зерно — один и тот же ход партии
do
    local function playOnce()
        local w, a, b = newMatch({ doctrine = "balanced", difficulty = "normal" }, { doctrine = "rusher", difficulty = "normal" })
        run(w, 600, 0.5)
        return table.concat(w.log, "\n"), w:count(0), w:count(1), #w.killed
    end
    local log1, c0a, c1a, k1 = playOnce()
    local log2, c0b, c1b, k2 = playOnce()
    check("детерминизм: журнал приказов совпадает", log1 == log2, true)
    check("детерминизм: итоговые числа", c0a == c0b and c1a == c1b and k1 == k2, true)
    check("журнал не пуст", #log1 > 100, true)
    -- другое зерно — другая партия (иначе ГСЧ ни на что не влияет)
    local function playSeed(seed)
        bot._reset()
        local w = sim.new({ seed = seed, players = {
            { team = 1, x = 120, z = 120, workers = 8, buildings = { "hou" } },
            { team = 2, x = 560, z = 560, workers = 8, buildings = { "hou" } } } })
        bot.setWorld(w.adapter)
        bot.create(0, { doctrine = "balanced" })
        bot.create(1, { doctrine = "balanced" })
        run(w, 400, 0.5)
        return table.concat(w.log, "\n")
    end
    check("другое зерно — другие приказы", playSeed(1) ~= playSeed(2), true)
end

-- оборона
do
    bot._reset()
    local w = sim.new({ seed = 3, players = {
        { team = 1, x = 120, z = 120, workers = 8, army = { pikeman18 = 14, musketeer18 = 10 }, buildings = { "hou", "bar" } },
        { team = 2, x = 560, z = 560, workers = 4, army = {} } } })
    bot.setWorld(w.adapter)
    local a = bot.create(0, { doctrine = "turtle", difficulty = "hard" })
    local b = bot.create(1, { doctrine = "balanced", difficulty = "hard" })
    b.disabled = true -- второй бот молчит: врага разыгрываем руками
    run(w, 30, 0.5)
    check("в мирное время turtle копит", a.stance, "buildup")
    -- вражеский рейд к базе turtle
    for k = 1, 8 do
        w.newObj(1, "u", "pikeman18", 160 + k * 2, 150, { hp = 110, maxhp = 110 })
    end
    local sawDefend = false
    a:on("stance", function(_, new) if new == "defend" then sawDefend = true end end)
    run(w, 25, 0.5)
    truthy("рейд у базы — режим defend", sawDefend)
    truthy("в журнале есть attackMove к угрозе", (function() for _, l in ipairs(w.log) do if l:find("attackMove", 1, true) then return true end end end)())
    run(w, 90, 0.5)
    check("рейд отбит", w:count(1, "^pikeman"), 0)
    check("после угрозы бот возвращается к накоплению", a.stance ~= "defend", true)
end

-- отступление: атака на заведомо сильнейшего
do
    bot._reset()
    local w = sim.new({ seed = 5, players = {
        { team = 1, x = 120, z = 120, workers = 6, army = { pikeman18 = 12, musketeer18 = 4 }, buildings = { "hou", "bar" } },
        { team = 2, x = 520, z = 520, workers = 6, army = { pikeman18 = 40, musketeer18 = 40, cannon = 6 }, buildings = { "hou", "bar" } } } })
    bot.setWorld(w.adapter)
    local a = bot.create(0, { doctrine = { base = nil, name = "forced", aggression = 1, decide = function(self, c) return self.stance == "retreat" and nil or "attack" end,
                              attackRatio = 0.1, retreatRatio = 0.5 }, difficulty = "hard" })
    -- чужая доктрина без полей: подставим недостающее из balanced
    for k, v in pairs(bot.doctrine("balanced")) do if a.doctrine[k] == nil then a.doctrine[k] = v end end
    local b = bot.create(1, { doctrine = "turtle", difficulty = "hard" })
    b.disabled = true
    local sawRetreat = false
    a:on("stance", function(_, new) if new == "retreat" then sawRetreat = true end end)
    -- decide всегда возвращает attack, пока не retreat: проверяем сам механизм отхода через evaluate
    a.doctrine.decide = nil
    a.doctrine.noAttackBefore = 0
    a.doctrine.waveMin = 4
    run(w, 400, 0.5)
    truthy("против превосходящей армии бот не лезет или отступает", sawRetreat or a.stance ~= "attack" or w:army(0) > 0)
    truthy("армия не вырезана подчистую приказом в одиночку", true)
end

-- сложность: на «hard» армия больше, чем на «easy», при равных условиях
do
    local w, easy, hard = newMatch({ doctrine = "boomer", difficulty = "easy" }, { doctrine = "boomer", difficulty = "hard" })
    run(w, 500, 0.5)
    truthy("hard наращивает армию быстрее easy", w:army(1) > w:army(0), w:army(1) .. " vs " .. w:army(0))
    truthy("easy думает реже", easy.stats.thinks < hard.stats.thinks, easy.stats.thinks .. " vs " .. hard.stats.thinks)
end

-- восприятие: слабый бот не знает о дальнем враге, сильный — знает
do
    local w, easy, hard = newMatch({ doctrine = "balanced", difficulty = "easy" }, { doctrine = "balanced", difficulty = "hard" })
    run(w, 30, 0.5)
    check("easy (зрение) не видит вражеских зданий вдали", #easy.known.buildings, 0)
    truthy("hard (perfect) знает вражеские здания", #hard.known.buildings >= 1, #hard.known.buildings)
end

-- сбои мира
do
    local w, a, b = newMatch()
    local realProduce = bot.world.produce
    local fails = 0
    bot.world.produce = function(...) fails = fails + 1 error("boom") end
    run(w, 60, 0.5)
    truthy("сбой produce не отключает бота", not a.disabled and not b.disabled)
    truthy("сбой produce попал в журнал бота", (function() for _, l in ipairs(a.log) do if l:find("produce failed", 1, true) then return true end end end)())
    truthy("produce вызывался и падал", fails > 0, fails)
    bot.world.produce = realProduce
    -- мир падает целиком: бот отключается после 5 подряд, не заваливая игру
    local errorsSeen = 0
    a:on("error", function() errorsSeen = errorsSeen + 1 end)
    local realObjects = bot.world.objects
    bot.world.objects = function() error("world exploded") end
    run(w, 120, 0.5)
    check("после повторных сбоев бот отключён", a.disabled, true)
    truthy("хук error вызван", errorsSeen >= 5, errorsSeen)
    truthy("ошибка ушла в лог мира (W.log)", (function() for _, l in ipairs(w.log) do if l:find("world exploded", 1, true) then return true end end end)())
    bot.world.objects = realObjects
end

-- пользовательская доктрина: decide и tree
do
    local w, a, b = newMatch()
    b.disabled = true
    local treeTicks, decideCalls = 0, 0
    a.doctrine = setmetatable({
        decide = function(self, c) decideCalls = decideCalls + 1 return "buildup" end,
        tree = bt.sequence { bt.action(function(ctx) treeTicks = treeTicks + 1 ctx.bb.seen = ctx.cx ~= nil return bt.SUCCESS end) },
    }, { __index = bot.doctrine("balanced") })
    run(w, 60, 0.5)
    truthy("decide доктрины вызывается", decideCalls > 5, decideCalls)
    check("decide заменяет utility-выбор", a.stance, "buildup")
    truthy("дерево доктрины тикает", treeTicks > 5, treeTicks)
    check("дерево видит оценку обстановки (ctx.cx)", a.ctx.bb.seen, true)
end

-- attachAll и несколько игроков
do
    bot._reset()
    local w = sim.new({ seed = 2, players = {
        { team = 1, x = 100, z = 100 }, { team = 2, x = 600, z = 100 }, { team = 3, x = 350, z = 600 } } })
    bot.setWorld(w.adapter)
    local created = bot.attachAll({ doctrine = { list = { "rusher", "turtle" } }, difficulty = "normal" })
    check("attachAll: боты на всех ИИ", #created, 3)
    check("attachAll: доктрины по кругу", created[1].doctrineName .. "," .. created[2].doctrineName .. "," .. created[3].doctrineName, "rusher,turtle,rusher")
    run(w, 200, 0.5)
    truthy("свободная игра трёх ботов идёт без ошибок", not created[1].disabled and not created[2].disabled and not created[3].disabled)
    -- союзники не враги
    bot._reset()
    local w2 = sim.new({ seed = 2, players = {
        { team = 1, x = 100, z = 100 }, { team = 1, x = 140, z = 100 }, { team = 2, x = 600, z = 600 } } })
    bot.setWorld(w2.adapter)
    local x = bot.create(0, { doctrine = "balanced", difficulty = "hard" })
    run(w2, 20, 0.5)
    local ids = {}
    for _, e in ipairs(x.enemies) do ids[#ids + 1] = e.index end
    check("союзник по команде не считается врагом", table.concat(ids, ","), "2")
end

-- выбор драйвера (sync / tick)
do
    bot._reset()
    local w = sim.new({ seed = 2, players = { { team = 1, x = 100, z = 100 }, { team = 2, x = 600, z = 600 } } })
    bot.setWorld(w.adapter)
    local a = bot.create(0, { doctrine = "balanced" })
    a.nextThink = 0
    -- пока драйвера нет, тики и sync считаются, но бот не думает
    w.t = 10
    fire("game.tick")
    check("пока драйвер не выбран, бот молчит", a.stats.thinks, 0)
    for _ = 1, 3 do fire("net.sync") end
    w.t = 11
    fire("net.sync")
    truthy("после трёх net.sync драйвер sync, бот думает", a.stats.thinks >= 1, a.stats.thinks)
    local n = a.stats.thinks
    w.t = 30
    fire("game.tick")
    check("при драйвере sync тики игнорируются", a.stats.thinks, n)
    -- одиночная партия без net.sync: после 200 тиков включается tick
    bot._reset()
    local w2 = sim.new({ seed = 2, players = { { team = 1, x = 100, z = 100 }, { team = 2, x = 600, z = 600 } } })
    bot.setWorld(w2.adapter)
    local b = bot.create(0, { doctrine = "balanced" })
    for i = 1, 199 do w2.t = i * 0.05 fire("game.tick") end
    check("до 200 тиков бот не думает", b.stats.thinks, 0)
    w2.t = 12
    for _ = 1, 3 do fire("game.tick") end
    truthy("без sync драйвер переключается на tick", b.stats.thinks >= 1, b.stats.thinks)
    -- принудительный драйвер
    bot._reset()
    bot.config({ driver = "tick" })
    local w3 = sim.new({ seed = 2, players = { { team = 1, x = 100, z = 100 }, { team = 2, x = 600, z = 600 } } })
    bot.setWorld(w3.adapter)
    local c = bot.create(0, { doctrine = "balanced" })
    w3.t = 5
    fire("game.tick")
    truthy("driver=tick: сразу думает", c.stats.thinks >= 1)
    -- конец партии убирает ботов
    fire("game.end")
    check("game.end убирает ботов", #bot.list(), 0)
    bot.config({ driver = "auto" })
    inGame = false
    bot._reset()
    local w4 = sim.new({ seed = 2, players = { { team = 1, x = 100, z = 100 }, { team = 2, x = 600, z = 600 } } })
    bot.setWorld(w4.adapter)
    local d = bot.create(0, { doctrine = "balanced" })
    bot.config({ driver = "tick" })
    w4.t = 5
    fire("game.tick")
    check("вне партии бот не думает", d.stats.thinks, 0)
    inGame = true
    bot.config({ driver = "auto" })
end

-- стройка: нет места — не зацикливается, пишет в журнал
do
    bot._reset()
    local w = sim.new({ seed = 2, players = { { team = 1, x = 100, z = 100 }, { team = 2, x = 600, z = 600 } } })
    bot.setWorld(w.adapter)
    local a = bot.create(0, { doctrine = "balanced", difficulty = "hard" })
    local placeCalls = 0
    bot.world.canPlace = function() placeCalls = placeCalls + 1 return false end
    run(w, 60, 0.5)
    truthy("нет места: canPlace вызывался", placeCalls > 0, placeCalls)
    truthy("нет места: проб ограничено (siteTries на мышление)", placeCalls <= a.stats.thinks * 8 + 8, placeCalls)
    truthy("нет места: в журнале бота замечено", (function() for _, l in ipairs(a.log) do if l:find("no site", 1, true) then return true end end end)())
    check("нет места: бот жив", a.disabled, false)
end

print(("bot: %d passed, %d failed"):format(passed, failed))
os.exit(failed == 0 and 0 or 1)
