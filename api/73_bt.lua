-- bt — деревья поведения (behavior trees) для ИИ в модах.
--
-- Чистый Lua: ничего не знает об игре и работает везде. Дерево — обычная таблица из узлов; состояние узлов
-- (какой потомок бежит, сколько ждать) хранится НЕ в дереве, а в контексте запуска, поэтому одно описание дерева
-- можно гонять для сотни юнитов или ботов, не копируя его.
--
--   local tree = bt.selector {
--       bt.sequence {                                   -- сначала пробуем атаку
--           bt.cond(function(c) return c.enemyNear end),
--           bt.action(function(c) c.attack() return bt.SUCCESS end),
--       },
--       bt.action(function(c) c.patrol() return bt.RUNNING end),   -- иначе патруль
--   }
--   local run = bt.new(tree, ctx)      -- ctx — ваша таблица (доска bb уже внутри ctx.bb)
--   run:tick()                         -- вызывать на каждом шаге мышления; вернёт "success"/"failure"/"running"
--
-- Статусы — строки bt.SUCCESS / bt.FAILURE / bt.RUNNING. Действие возвращает статус, true (success), false
-- (failure) или nil (success).
--
-- Узлы:  sequence, selector, memSequence, memSelector (помнят бегущего потомка), parallel{ policy },
--        inverter, succeeder, failer, loop(n), retry(n), untilFail, cooldown(sec), timeout(sec), wait(sec),
--        cond(fn), action(fn), guard(fn, child), random{...} (случайный потомок: нужен ctx.rng).
-- Время — ctx.now() (игровое!). В сети решения ИИ должны быть одинаковыми у всех, поэтому os.clock здесь
-- не используется: без ctx.now узлы cooldown/timeout/wait берут bt.clock() (scheduler.now()/GetGameTime).
--
-- Отладка: ctx.trace = function(node, status) ... end вызывается после каждого узла; bt.describe(tree) —
-- текст дерева; run:path() — путь бегущих узлов.

bt = {}

bt.SUCCESS, bt.FAILURE, bt.RUNNING = "success", "failure", "running"
local S, F, R = bt.SUCCESS, bt.FAILURE, bt.RUNNING

-- Игровое время: scheduler.now() (GetGameTime), иначе натив, иначе 0. Намеренно не os.clock.
function bt.clock()
    local sch = rawget(_ENV, "scheduler")
    if type(sch) == "table" and type(sch.now) == "function" then
        local ok, v = pcall(sch.now)
        if ok and type(v) == "number" then return v end
    end
    return 0
end

local function now(ctx)
    if type(ctx.now) == "function" then return ctx.now() end
    return bt.clock()
end

local function norm(v)
    if v == S or v == F or v == R then return v end
    if v == true or v == nil then return S end
    if v == false then return F end
    error("bt: a node returned '" .. tostring(v) .. "' (expected bt.SUCCESS, bt.FAILURE, bt.RUNNING, true, false or nil)", 3)
end

-- Состояние узла в контексте: ctx.__bt[node] = {...}
local function st(ctx, node)
    local all = ctx.__bt
    if not all then all = {}; ctx.__bt = all end
    local s = all[node]
    if not s then s = {}; all[node] = s end
    return s
end

local function node(kind, fields)
    fields.kind = kind
    return fields
end

local function children(list, where)
    if type(list) ~= "table" or #list == 0 then error("bt." .. where .. ": pass a non-empty list of nodes", 3) end
    for i, c in ipairs(list) do
        if type(c) ~= "table" or not c.kind then error("bt." .. where .. ": element " .. i .. " is not a node", 3) end
    end
    return list
end

function bt.sequence(list) return node("sequence", { children = children(list, "sequence") }) end
function bt.selector(list) return node("selector", { children = children(list, "selector") }) end
function bt.memSequence(list) return node("memSequence", { children = children(list, "memSequence") }) end
function bt.memSelector(list) return node("memSelector", { children = children(list, "memSelector") }) end
function bt.random(list) return node("random", { children = children(list, "random") }) end

-- parallel: policy = { success = "all"|"any", failure = "any"|"all" } (по умолчанию all / any)
function bt.parallel(list, policy)
    policy = policy or {}
    return node("parallel", { children = children(list, "parallel"), success = policy.success or "all",
                              failure = policy.failure or "any" })
end

local function decorator(kind, child, extra)
    if type(child) ~= "table" or not child.kind then error("bt." .. kind .. ": pass a node", 3) end
    extra = extra or {}
    extra.child = child
    return node(kind, extra)
end

function bt.inverter(c) return decorator("inverter", c) end
function bt.succeeder(c) return decorator("succeeder", c) end
function bt.failer(c) return decorator("failer", c) end
function bt.untilFail(c) return decorator("untilFail", c) end
function bt.loop(n, c) return decorator("loop", c, { n = n }) end              -- n раз подряд (nil — бесконечно)
function bt.retry(n, c) return decorator("retry", c, { n = n }) end            -- до n попыток до первого success
function bt.cooldown(sec, c) return decorator("cooldown", c, { sec = sec }) end -- после завершения не чаще раза в sec
function bt.timeout(sec, c) return decorator("timeout", c, { sec = sec }) end   -- бежит не дольше sec, потом failure
function bt.guard(fn, c) return decorator("guard", c, { fn = fn }) end          -- пока fn(ctx) истинна — тикает child

function bt.wait(sec) return node("wait", { sec = sec }) end
function bt.cond(fn)
    if type(fn) ~= "function" then error("bt.cond: pass a function", 2) end
    return node("cond", { fn = fn })
end
function bt.action(fn, name)
    if type(fn) ~= "function" then error("bt.action: pass a function", 2) end
    return node("action", { fn = fn, name = name })
end

-- Дать узлу имя для трассировки и describe.
function bt.named(name, n)
    n.name = name
    return n
end

local tickNode

local function finish(ctx, n, status)
    if ctx.trace then ctx.trace(n, status) end
    return status
end

local function reset(ctx, n)
    local all = ctx.__bt
    if all then all[n] = nil end
    if n.children then for _, c in ipairs(n.children) do reset(ctx, c) end end
    if n.child then reset(ctx, n.child) end
end
bt.resetNode = reset

local _impl = {}

function _impl.sequence(ctx, n)
    for _, c in ipairs(n.children) do
        local r = tickNode(ctx, c)
        if r ~= S then return r end
    end
    return S
end

function _impl.selector(ctx, n)
    for _, c in ipairs(n.children) do
        local r = tickNode(ctx, c)
        if r ~= F then return r end
    end
    return F
end

function _impl.memSequence(ctx, n)
    local s = st(ctx, n)
    local i = s.i or 1
    while i <= #n.children do
        local r = tickNode(ctx, n.children[i])
        if r == R then s.i = i return R end
        if r == F then s.i = nil return F end
        i = i + 1
    end
    s.i = nil
    return S
end

function _impl.memSelector(ctx, n)
    local s = st(ctx, n)
    local i = s.i or 1
    while i <= #n.children do
        local r = tickNode(ctx, n.children[i])
        if r == R then s.i = i return R end
        if r == S then s.i = nil return S end
        i = i + 1
    end
    s.i = nil
    return F
end

function _impl.random(ctx, n)
    local s = st(ctx, n)
    if not s.pick then
        local rng = ctx.rng
        if not rng then error("bt.random: ctx.rng (with :nextInt(min, max)) is required for determinism", 0) end
        s.pick = rng:nextInt(1, #n.children)
    end
    local r = tickNode(ctx, n.children[s.pick])
    if r ~= R then s.pick = nil end
    return r
end

function _impl.parallel(ctx, n)
    local ok, bad, running = 0, 0, 0
    for _, c in ipairs(n.children) do
        local r = tickNode(ctx, c)
        if r == S then ok = ok + 1 elseif r == F then bad = bad + 1 else running = running + 1 end
    end
    local total = #n.children
    if n.failure == "any" and bad > 0 then return F end
    if n.failure == "all" and bad == total then return F end
    if n.success == "all" and ok == total then return S end
    if n.success == "any" and ok > 0 then return S end
    return R
end

function _impl.inverter(ctx, n)
    local r = tickNode(ctx, n.child)
    if r == S then return F elseif r == F then return S end
    return R
end
function _impl.succeeder(ctx, n)
    local r = tickNode(ctx, n.child)
    return r == R and R or S
end
function _impl.failer(ctx, n)
    local r = tickNode(ctx, n.child)
    return r == R and R or F
end
function _impl.untilFail(ctx, n)
    local r = tickNode(ctx, n.child)
    if r == F then return S end
    return R
end

function _impl.loop(ctx, n)
    local s = st(ctx, n)
    s.count = s.count or 0
    local r = tickNode(ctx, n.child)
    if r == R then return R end
    if r == F then s.count = nil return F end
    s.count = s.count + 1
    if n.n and s.count >= n.n then s.count = nil return S end
    return R
end

function _impl.retry(ctx, n)
    local s = st(ctx, n)
    s.tries = s.tries or 0
    local r = tickNode(ctx, n.child)
    if r == S then s.tries = nil return S end
    if r == R then return R end
    s.tries = s.tries + 1
    if s.tries >= n.n then s.tries = nil return F end
    return R
end

function _impl.cooldown(ctx, n)
    local s = st(ctx, n)
    local t = now(ctx)
    if s.readyAt and t < s.readyAt then return F end
    local r = tickNode(ctx, n.child)
    if r ~= R then s.readyAt = t + n.sec end
    return r
end

function _impl.timeout(ctx, n)
    local s = st(ctx, n)
    local t = now(ctx)
    s.since = s.since or t
    if t - s.since >= n.sec then
        reset(ctx, n.child)
        s.since = nil
        return F
    end
    local r = tickNode(ctx, n.child)
    if r ~= R then s.since = nil end
    return r
end

function _impl.guard(ctx, n)
    if not n.fn(ctx) then
        reset(ctx, n.child)
        return F
    end
    return tickNode(ctx, n.child)
end

function _impl.wait(ctx, n)
    local s = st(ctx, n)
    local t = now(ctx)
    s.since = s.since or t
    if t - s.since >= n.sec then
        s.since = nil
        return S
    end
    return R
end

function _impl.cond(ctx, n) return n.fn(ctx) and S or F end

function _impl.action(ctx, n) return norm(n.fn(ctx)) end

tickNode = function(ctx, n)
    local h = _impl[n.kind]
    if not h then error("bt: unknown node kind '" .. tostring(n.kind) .. "'", 2) end
    local r = h(ctx, n)
    local s = st(ctx, n)
    s.last = r
    return finish(ctx, n, r)
end

-- Один тик дерева с контекстом. Возвращает статус.
function bt.tick(tree, ctx)
    if type(tree) ~= "table" or not tree.kind then error("bt.tick: pass a tree", 2) end
    if type(ctx) ~= "table" then error("bt.tick: pass a context table", 2) end
    ctx.bb = ctx.bb or {}
    return tickNode(ctx, tree)
end

-- Запуск дерева с собственным контекстом: run:tick(), run:reset(), run:status(), run:path().
function bt.new(tree, ctx)
    ctx = ctx or {}
    ctx.bb = ctx.bb or {}
    local run = { tree = tree, ctx = ctx, last = nil }
    function run:tick() self.last = bt.tick(self.tree, self.ctx) return self.last end
    function run:reset() self.ctx.__bt = nil self.last = nil end
    function run:status() return self.last end
    function run:path()
        local out = {}
        local function walk(n)
            local s = self.ctx.__bt and self.ctx.__bt[n]
            if s and s.last == R then
                out[#out + 1] = n.name or n.kind
                if n.children then for _, c in ipairs(n.children) do walk(c) end end
                if n.child then walk(n.child) end
            end
        end
        walk(self.tree)
        return out
    end
    return run
end

-- Текстовое дерево: отступы, имена, параметры.
function bt.describe(tree)
    local lines = {}
    local function walk(n, depth)
        local extra = ""
        if n.sec then extra = " " .. n.sec .. "s" elseif n.n then extra = " x" .. n.n end
        lines[#lines + 1] = string.rep("  ", depth) .. (n.name and (n.name .. " <" .. n.kind .. ">") or n.kind) .. extra
        if n.children then for _, c in ipairs(n.children) do walk(c, depth + 1) end end
        if n.child then walk(n.child, depth + 1) end
    end
    walk(tree, 0)
    return table.concat(lines, "\n")
end
