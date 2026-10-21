-- abilities.v2 — способности второго поколения: стоимость, заряды, дальность, цели, статусы, структурированный результат.
-- Живёт РЯДОМ со старым API (21_abilities.lua: define/fire/get/list/ready — он не тронут и работает как раньше)
-- в поле abilities.v2 той же таблицы.
--
--   abilities.v2.define("airstrike", {
--       title = "UI.ABILITIES.AIRSTRIKE.TITLE", description = "UI.ABILITIES.AIRSTRIKE.DESCRIPTION",
--       target = "point",            -- unit | building | point | area | self | direction
--       range = 80,                  -- от caster до цели (nil — без ограничения; тогда caster не обязателен)
--       radius = 12,                 -- для area; для damage по умолчанию тоже
--       cooldown = 30,               -- секунд игрового времени; на (игрок, способность), perCaster = true — на юнита
--       cost = { gold = 300 },       -- ресурсы (economy.link(savedata) или abilities.v2.link{ resources = {get=, add=} })
--       charges = 2, chargeTime = 20,-- сколько запасено и за сколько секунд возвращается один
--       castTime = 0,                -- > 0: состояние casting, execute через castTime секунд
--       refundOnCancel = true,       -- отмена вернёт стоимость, заряд и кулдаун
--       damage = { amount = 500, radius = 12, target = "all", effect = "cannon" },   -- через старый abilities.fire
--       statuses = { { name = "burning", duration = 5, damage = 10 } },              -- на цель (unit/building/self)
--       requires = function(ctx) return true end,     -- true | false, "reason"
--       targets = function(ctx) return { handle, ... } end,  -- (необязательно) кого считать целями статусов
--       execute = function(ctx) end,                  -- основная работа (мир меняет только она и damage/statuses)
--       onStart = function(ctx) end, onFinish = function(ctx, result) end, onCancel = function(ctx, reason) end,
--       fx = function(ctx) end, sound = ..., projectile = ..., animation = ...,   -- «хуки» зрелищ: просто функции, зовутся перед execute
--       requireVisible = true,       -- нужна link{ visible = function(player, x, z) }; точечной видимости в api нет
--   })
--   local r = abilities.v2.fire(player, "airstrike", { caster = h, x = 100, z = 50, seq = 77 })
--   -- r = { ok = false, reason = "out_of_range", ability = "airstrike", tick = 18220, detail = ... }
--   --   или { ok = true, ability, tick, cast = "a5", state = "finished" | "casting" }
--
-- ПРИЧИНЫ ОТКАЗА (reason): unknown_ability, client_side, no_game, bad_player, duplicate_command, caster_dead,
-- no_caster, not_owner, bad_target, target_dead, wrong_target_kind, out_of_range, not_visible, requirement_failed,
-- cooldown, no_charges, insufficient_resource, no_resource_backend, busy, execute_error.
-- Порядок проверок именно такой; первая сработавшая и есть reason.
--
-- ЗАЩИТА. fire() меняет мир -> только server/shared (на клиенте reason = "client_side"). Клиент шлёт запрос
-- abilities.v2.request(player, name, params): на клиенте уходит через link{ send = fn(kind, payload) }, сервер в
-- своём net.on зовёт abilities.v2.handleRequest(fromPlayer, payload): payload очищается от лишних полей, игрок
-- должен владеть caster, повторный seq отклоняется, способность после смерти caster — тоже. Результат, cooldown и
-- урон считает только сервер.
-- Смерть caster во время casting -> отмена "caster_died". game.end/game.menu сбрасывают всё.
-- Журнал: abilities.v2.log(), хук abilities.v2.onResult(fn). Для ИИ: abilities.v2.can(player, name, params) -> ok, reason.
--
-- Сторона: server/shared. Не проверено в игре; сетевой журнал/Desync Watchdog требуют C++ (см. core-api-report.md).

abilities.v2 = {}

local defs = {}
local state = {}        -- [key] = { readyAt, charges, lastAt }
local casts = {}        -- [id] = cast
local castSeq = 0
local seen, seenOrder = {}, {}   -- дедупликация seq
local SEEN_MAX = 256
local journal, JOURNAL_MAX = {}, 64
local resultHooks = {}
local backend = {}
local tickSub = nil
local ready = false

local function say(level, text)
    local l = rawget(_ENV, "log")
    if l and l[level] then l[level](text) else
        local p = rawget(_ENV, "print")
        if p then p(text) end
    end
end

local function gtime()
    local ok, t = pcall(function() return native.GetGameTime() end)
    return ok and tonumber(t) or 0
end

local function finite(v)
    return type(v) == "number" and v == v and v ~= math.huge and v ~= -math.huge
end

local TARGETS = { unit = true, building = true, point = true, area = true, self = true, direction = true }

-- ---------- определение ----------

function abilities.v2.define(name, spec)
    if type(name) ~= "string" or not name:match("^[%a_][%w_%.%-]*$") then
        error("abilities.v2.define: invalid ability id", 2)
    end
    if type(spec) ~= "table" then error("abilities.v2.define: spec must be a table", 2) end
    local target = spec.target or "point"
    if not TARGETS[target] then
        error("abilities.v2.define: target must be unit, building, point, area, self or direction", 2)
    end
    local function number(v, field, min)
        if v == nil then return nil end
        if not finite(v) or v < (min or 0) then error("abilities.v2.define: " .. field .. " must be a number >= " .. (min or 0), 3) end
        return v
    end
    local def = {
        id = name, title = spec.title, description = spec.description, target = target,
        range = number(spec.range, "range"), radius = number(spec.radius, "radius"),
        cooldown = number(spec.cooldown, "cooldown") or 0,
        castTime = number(spec.castTime, "castTime") or 0,
        charges = spec.charges and math.tointeger(spec.charges) or nil,
        chargeTime = number(spec.chargeTime, "chargeTime"),
        perCaster = spec.perCaster == true,
        refundOnCancel = spec.refundOnCancel ~= false,
        requireVisible = spec.requireVisible == true,
        cost = {},
        damage = spec.damage, statuses = spec.statuses,
        requires = spec.requires, targets = spec.targets, execute = spec.execute,
        onStart = spec.onStart, onFinish = spec.onFinish, onCancel = spec.onCancel,
        fx = spec.fx, sound = spec.sound, projectile = spec.projectile, animation = spec.animation,
        owner = spec.owner,
    }
    if spec.charges ~= nil and (not def.charges or def.charges < 1) then
        error("abilities.v2.define: charges must be an integer >= 1", 2)
    end
    if spec.cost ~= nil then
        if type(spec.cost) ~= "table" then error("abilities.v2.define: cost must be { resource = amount }", 2) end
        for res, amount in pairs(spec.cost) do
            if type(res) ~= "string" or not finite(amount) or amount < 0 then
                error("abilities.v2.define: cost." .. tostring(res) .. " must be a number >= 0", 2)
            end
            def.cost[res] = amount
        end
    end
    for _, key in ipairs({ "requires", "targets", "execute", "onStart", "onFinish", "onCancel", "fx", "sound", "projectile", "animation" }) do
        if def[key] ~= nil and type(def[key]) ~= "function" then
            error("abilities.v2.define: " .. key .. " must be a function", 2)
        end
    end
    if def.damage ~= nil then
        if type(def.damage) ~= "table" or not finite(def.damage.amount) then
            error("abilities.v2.define: damage must be { amount = number, radius = number }", 2)
        end
        -- старая система считает урон по кругу и держит свой кулдаун (здесь 0: кулдаун ведём сами)
        abilities.define("v2_" .. name, { cooldown = 0, damage = math.floor(def.damage.amount),
            radius = def.damage.radius or def.radius or 0, target = def.damage.target or "all",
            effect = def.damage.effect or "cannon", ignorePeace = def.damage.ignorePeace })
    end
    if def.statuses ~= nil and type(def.statuses) ~= "table" then
        error("abilities.v2.define: statuses must be a list", 2)
    end
    defs[name] = def
    return true
end

function abilities.v2.get(name)
    local d = defs[name]
    if not d then return nil end
    local copy = {}
    for k, v in pairs(d) do copy[k] = v end
    local cost = {}
    for k, v in pairs(d.cost) do cost[k] = v end
    copy.cost = cost
    return copy
end

function abilities.v2.list()
    local out = {}
    for name in pairs(defs) do out[#out + 1] = name end
    table.sort(out)
    return out
end

-- Название для интерфейса: через locale (если подключён), иначе ключ как есть.
function abilities.v2.title(name)
    local d = defs[name]
    if not d or not d.title then return name end
    if locale and locale.get then
        local ok, v = pcall(locale.get, d.title)
        if ok and v then return v end
    end
    return d.title
end

function abilities.v2.link(t)
    if type(t) ~= "table" then error("abilities.v2.link: pass a table", 2) end
    for k, v in pairs(t) do backend[k] = v end
end

-- ---------- служебное ----------

local function resources()
    if backend.resources then return backend.resources end
    if economy and economy.get and economy.add then return { get = economy.get, add = economy.add } end
    return nil
end

local function handleOf(obj)
    if obj == nil then return nil end
    if type(obj) == "string" then return objects.byId(obj) end
    local h = math.tointeger(tonumber(obj))
    if h and h ~= 0 and objects.alive(h) then return h end
    return nil
end

local function posOf(h)
    local ok, x, z = pcall(objects.pos, h)
    if ok and x ~= nil then return x, z end
    return nil
end

local function stateKey(def, player, caster)
    if def.perCaster then return def.id .. "|" .. tostring(player) .. "|" .. tostring(caster or 0) end
    return def.id .. "|" .. tostring(player)
end

-- Сколько зарядов сейчас (с ленивым восстановлением). Возвращает число или nil (заряды не ограничены).
local function chargesNow(def, st, now)
    if not def.charges then return nil end
    if st.charges == nil then st.charges, st.lastAt = def.charges, now end
    if def.chargeTime and def.chargeTime > 0 and st.charges < def.charges then
        local gained = math.floor((now - st.lastAt) / def.chargeTime)
        if gained > 0 then
            st.charges = math.min(def.charges, st.charges + gained)
            st.lastAt = (st.charges >= def.charges) and now or (st.lastAt + gained * def.chargeTime)
        end
    elseif st.charges >= def.charges then
        st.lastAt = now
    end
    return st.charges
end

local function result(ok, def, name, now, extra)
    local r = { ok = ok, ability = name, tick = now }
    if extra then for k, v in pairs(extra) do r[k] = v end end
    return r
end

local function remember(r, player)
    r.player = player
    journal[#journal + 1] = r
    if #journal > JOURNAL_MAX then table.remove(journal, 1) end
    for _, fn in ipairs(resultHooks) do
        local ok, err = pcall(fn, r)
        if not ok then say("warn", "abilities.v2: onResult hook failed: " .. tostring(err)) end
    end
    say(r.ok and "info" or "warn", ("ability %s by %s: %s%s"):format(tostring(r.ability), tostring(player),
        r.ok and (r.state or "ok") or "refused", r.reason and (" (" .. r.reason .. ")") or ""))
end

-- ---------- проверка (без изменений мира) ----------

-- Возвращает nil, ctx — если можно; либо reason, detail.
local function validate(player, name, params, forDryRun)
    local def = defs[name]
    if not def then return "unknown_ability", tostring(name) end
    if not game.exec then return "client_side", "send a request to the host (abilities.v2.request)" end
    if not game.isInGame() then return "no_game" end
    if not math.tointeger(tonumber(player)) then return "bad_player" end
    player = math.tointeger(tonumber(player))
    params = params or {}
    if type(params) ~= "table" then return "bad_target", "params must be a table" end

    if params.seq ~= nil and not forDryRun and seen[tostring(player) .. ":" .. tostring(params.seq)] then
        return "duplicate_command", tostring(params.seq)
    end

    local casterH
    if params.caster ~= nil then
        casterH = handleOf(params.caster)
        if not casterH then return "caster_dead" end
        local ok, pl = pcall(objects.get, casterH, "pl")
        if ok and pl ~= nil and pl ~= player then return "not_owner", "caster belongs to player " .. tostring(pl) end
    end

    local ctx = { ability = name, player = player, caster = casterH, tick = gtime(), params = params, radius = params.radius or def.radius }
    local t = def.target
    if t == "point" or t == "area" then
        if not finite(params.x) or not finite(params.z) then return "bad_target", "x and z are required" end
        ctx.x, ctx.z = params.x, params.z
        if t == "area" then
            if ctx.radius ~= nil and (not finite(ctx.radius) or ctx.radius < 0) then return "bad_target", "radius" end
            if def.radius and ctx.radius and ctx.radius > def.radius then ctx.radius = def.radius end
        end
    elseif t == "unit" or t == "building" then
        local th = handleOf(params.target)
        if not th then return params.target == nil and "bad_target" or "target_dead", "target" end
        local snap = objects.snapshotOf and objects.snapshotOf(params.target)
        if snap and snap.kind and snap.kind ~= t then return "wrong_target_kind", "need " .. t .. ", got " .. snap.kind end
        ctx.target = th
        ctx.x, ctx.z = posOf(th)
    elseif t == "self" then
        if not casterH then return "no_caster", "target = self needs a caster" end
        ctx.target = casterH
        ctx.x, ctx.z = posOf(casterH)
    elseif t == "direction" then
        if not finite(params.dx) or not finite(params.dz) then return "bad_target", "dx and dz are required" end
        local len = math.sqrt(params.dx * params.dx + params.dz * params.dz)
        if len < 1e-9 then return "bad_target", "direction has zero length" end
        ctx.dx, ctx.dz = params.dx / len, params.dz / len
        if casterH then ctx.x, ctx.z = posOf(casterH) elseif finite(params.x) and finite(params.z) then ctx.x, ctx.z = params.x, params.z end
        if ctx.x == nil then return "no_caster", "direction needs a caster or x/z origin" end
    end

    if def.range and t ~= "direction" and t ~= "self" then
        if not casterH then return "no_caster", "range check needs a caster" end
        local cx, cz = posOf(casterH)
        if cx and ctx.x then
            local dx, dz = ctx.x - cx, ctx.z - cz
            if dx * dx + dz * dz > def.range * def.range then
                return "out_of_range", string.format("%.1f > %.1f", math.sqrt(dx * dx + dz * dz), def.range)
            end
        end
    end

    if def.requireVisible and backend.visible and ctx.x and not backend.visible(player, ctx.x, ctx.z) then
        return "not_visible"
    end

    if def.requires then
        local ok, good, why = pcall(def.requires, ctx)
        if not ok then return "requirement_failed", tostring(good) end
        if good ~= true then return "requirement_failed", why end
    end

    if casterH then
        for _, c in pairs(casts) do
            if c.state == "casting" and c.caster == casterH and c.ability == name then return "busy" end
        end
    end
    local now = ctx.tick
    local st = state[stateKey(def, player, casterH)] or {}
    if st.readyAt and now < st.readyAt then return "cooldown", string.format("%.2f", st.readyAt - now) end
    if def.charges then
        local c = chargesNow(def, st, now)
        if c <= 0 then return "no_charges" end
    end

    if next(def.cost) then
        local r = resources()
        if not r then return "no_resource_backend", "economy is not linked" end
        local res = {}
        for k in pairs(def.cost) do res[#res + 1] = k end
        table.sort(res)
        for _, k in ipairs(res) do
            if (tonumber(r.get(player, k)) or 0) < def.cost[k] then return "insufficient_resource", k end
        end
    end

    ctx.def = def
    return nil, ctx
end

function abilities.v2.can(player, name, params)
    local reason, detail = validate(player, name, params, true)
    if reason then return false, reason, detail end
    return true
end

-- ---------- применение ----------

local function refund(cast)
    local def = defs[cast.ability]
    if not def then return end
    local r = resources()
    if r and next(cast.paid) then
        for res, amount in pairs(cast.paid) do pcall(r.add, cast.player, res, amount) end
    end
    local st = state[cast.key]
    if st then
        if cast.usedCharge and def.charges and st.charges then st.charges = math.min(def.charges, st.charges + 1) end
        st.readyAt = cast.prevReady
    end
end

local function call(fn, ...)
    if not fn then return true end
    local ok, err = pcall(fn, ...)
    if not ok then say("warn", "abilities.v2: callback failed: " .. tostring(err)) end
    return ok, err
end

local function perform(cast)
    local def, ctx = defs[cast.ability], cast.ctx
    ctx.tick = gtime()
    local ok, err = pcall(function()
        call(def.fx, ctx) call(def.sound, ctx) call(def.projectile, ctx) call(def.animation, ctx)
        if def.damage and ctx.x then
            abilities.fire("v2_" .. def.id, ctx.x, ctx.z, { owner = cast.player, source = ctx.caster or 0,
                radius = (def.target == "area" and ctx.radius) or def.damage.radius })
        end
        if def.statuses then
            local victims = def.targets and def.targets(ctx) or (ctx.target and { ctx.target }) or {}
            local sb = backend.status or status
            for _, h in ipairs(victims) do
                for _, s in ipairs(def.statuses) do
                    local spec = {}
                    for k, v in pairs(s) do spec[k] = v end
                    spec.name = nil
                    sb.add(h, s.name, spec)
                end
            end
        end
        if def.execute then def.execute(ctx) end
    end)
    return ok, err
end

local function finish(cast, ok, err)
    local def = defs[cast.ability]
    if ok then
        cast.state = "finished"
        if def then call(def.onFinish, cast.ctx, { ok = true }) end
    else
        cast.state, cast.reason = "cancelled", "execute_error"
        cast.error = tostring(err)
        refund(cast)
        if def then call(def.onCancel, cast.ctx, "execute_error") end
    end
end

local function ensureTick()
    if tickSub then return end
    local pending = false
    for _, c in pairs(casts) do if c.state == "casting" then pending = true end end
    if not pending then return end
    tickSub = events.on("game.tick", function()
        local now = gtime()
        local ids = {}
        for id, c in pairs(casts) do if c.state == "casting" then ids[#ids + 1] = id end end
        table.sort(ids, function(a, b) return tonumber(a:sub(2)) < tonumber(b:sub(2)) end)
        for _, id in ipairs(ids) do
            local c = casts[id]
            if c and c.state == "casting" then
                if c.casterId and objects.byId(c.casterId) ~= c.caster then
                    abilities.v2.cancel(id, "caster_died")      -- умер или хендл достался другому объекту
                elseif c.targetId and objects.byId(c.targetId) ~= c.ctx.target then
                    abilities.v2.cancel(id, "target_dead")
                elseif now >= c.executeAt then
                    local ok, err = perform(c)
                    finish(c, ok, err)
                    c.result = result(ok, nil, c.ability, now, { cast = id, state = c.state, reason = c.reason, detail = c.error })
                    remember(c.result, c.player)
                end
            end
        end
        local more = false
        for _, c in pairs(casts) do if c.state == "casting" then more = true end end
        if not more and tickSub then events.off(tickSub) tickSub = nil end
    end)
end

local function setup()
    if ready then return end
    ready = true
    objects._ensureEvents()
    objects._onReset(function()
        state, casts, seen, seenOrder = {}, {}, {}, {}
    end)
end

function abilities.v2.fire(player, name, params)
    setup()
    local now = gtime()
    local reason, ctxOrDetail = validate(player, name, params, false)
    if reason then
        local r = result(false, nil, name, now, { reason = reason, detail = ctxOrDetail })
        remember(r, player)
        return r
    end
    local ctx = ctxOrDetail
    local def = ctx.def
    ctx.def = nil
    player = math.tointeger(tonumber(player))

    -- seq помечаем только у принятых и у отказанных по существу — нет: у любых дошедших сюда (повтор не пройдёт)
    if params and params.seq ~= nil then
        local k = tostring(player) .. ":" .. tostring(params.seq)
        seen[k] = true
        seenOrder[#seenOrder + 1] = k
        if #seenOrder > SEEN_MAX then seen[table.remove(seenOrder, 1)] = nil end
    end

    -- платим, расходуем заряд, ставим кулдаун
    local key = stateKey(def, player, ctx.caster)
    state[key] = state[key] or {}
    local st = state[key]
    castSeq = castSeq + 1
    -- хендлы движка переиспользуются: рядом с ними храним стабильные ID и перед применением сверяем
    local cast = { id = "a" .. castSeq, ability = name, player = player, caster = ctx.caster, key = key, ctx = ctx,
                   casterId = ctx.caster and objects.id(ctx.caster) or nil,
                   targetId = ctx.target and objects.id(ctx.target) or nil,
                   state = "casting", startedAt = now, paid = {}, prevReady = st.readyAt }
    local rs = resources()
    if rs then
        local names = {}
        for k in pairs(def.cost) do names[#names + 1] = k end
        table.sort(names)
        for _, k in ipairs(names) do
            if def.cost[k] > 0 then
                if rs.add(player, k, -def.cost[k]) == false then
                    for res, amount in pairs(cast.paid) do pcall(rs.add, player, res, amount) end
                    local r = result(false, nil, name, now, { reason = "insufficient_resource", detail = k })
                    remember(r, player)
                    return r
                end
                cast.paid[k] = def.cost[k]
            end
        end
    end
    if def.charges then
        chargesNow(def, st, now)
        st.charges = st.charges - 1
        cast.usedCharge = true
    end
    if def.cooldown > 0 then st.readyAt = now + def.cooldown end
    casts[cast.id] = cast
    ctx.cast = cast.id

    call(def.onStart, ctx)
    local r
    if def.castTime > 0 then
        cast.executeAt = now + def.castTime
        r = result(true, nil, name, now, { cast = cast.id, state = "casting" })
        ensureTick()
    else
        local ok, err = perform(cast)
        finish(cast, ok, err)
        if ok then
            r = result(true, nil, name, now, { cast = cast.id, state = "finished" })
        else
            r = result(false, nil, name, now, { reason = "execute_error", detail = tostring(err), cast = cast.id, state = "cancelled" })
        end
    end
    cast.result = r
    remember(r, player)
    return r
end

abilities.v2.register, abilities.v2.use = abilities.v2.define, abilities.v2.fire

-- Отменить применение, пока оно в состоянии casting. Возвращает true / false, причина.
function abilities.v2.cancel(castId, reason)
    local c = casts[castId]
    if not c then return false, "unknown_cast" end
    if c.state ~= "casting" then return false, "not_casting" end
    reason = reason or "cancelled"
    c.state, c.reason = "cancelled", reason
    local def = defs[c.ability]
    if def and def.refundOnCancel then refund(c) end
    if def then call(def.onCancel, c.ctx, reason) end
    c.result = result(false, nil, c.ability, gtime(), { reason = reason, cast = castId, state = "cancelled" })
    remember(c.result, c.player)
    return true
end

-- Отменить все применения юнита (смерть, оглушение).
function abilities.v2.cancelCaster(caster, reason)
    local h = math.tointeger(tonumber(caster))
    local ids = {}
    for id, c in pairs(casts) do if c.state == "casting" and c.caster == h then ids[#ids + 1] = id end end
    table.sort(ids)
    for _, id in ipairs(ids) do abilities.v2.cancel(id, reason or "caster_cancelled") end
    return #ids
end

-- Состояние применения: "casting" | "finished" | "cancelled" | nil.
function abilities.v2.state(castId)
    local c = casts[castId]
    return c and c.state or nil, c and c.reason or nil
end

-- Сколько осталось до готовности (секунды, 0 — готова) и зарядов (nil — не ограничены).
function abilities.v2.status(player, name, caster)
    local def = defs[name]
    if not def then return nil end
    local st = state[stateKey(def, player, caster and handleOf(caster))] or {}
    local now = gtime()
    local left = st.readyAt and math.max(0, st.readyAt - now) or 0
    return { cooldownLeft = left, charges = def.charges and chargesNow(def, st, now) or nil }
end

-- ---------- сеть ----------

local REQUEST_KEYS = { caster = true, target = true, x = true, z = true, dx = true, dz = true, radius = true, seq = true }

-- Клиент: попросить сервер. На server/shared просто применяет. Возвращает результат или { ok = nil, sent = true }.
function abilities.v2.request(player, name, params)
    if game.exec then return abilities.v2.fire(player, name, params) end
    if type(backend.send) ~= "function" then
        return { ok = false, reason = "no_channel", ability = name, tick = gtime() }
    end
    local clean = {}
    for k, v in pairs(params or {}) do if REQUEST_KEYS[k] then clean[k] = v end end
    backend.send("ability.request", { ability = name, params = clean })
    return { sent = true, ability = name }
end

-- Сервер: обработка пришедшего запроса. fromPlayer — игрок, которого сеть признала отправителем (не из payload!).
function abilities.v2.handleRequest(fromPlayer, payload)
    setup()
    local now = gtime()
    if type(payload) ~= "table" or type(payload.ability) ~= "string" or type(payload.params) ~= "table" then
        local r = result(false, nil, type(payload) == "table" and payload.ability or "?", now, { reason = "bad_request" })
        remember(r, fromPlayer)
        return r
    end
    local clean = {}
    for k, v in pairs(payload.params) do
        local tv = type(v)
        if REQUEST_KEYS[k] and (tv == "number" or tv == "string") then clean[k] = v end
    end
    -- caster из сети — только число/ID; чужого юнита отсекает проверка владельца в validate
    return abilities.v2.fire(fromPlayer, payload.ability, clean)
end

function abilities.v2.log() return journal end

function abilities.v2.onResult(fn)
    if type(fn) ~= "function" then error("abilities.v2.onResult: fn must be a function", 2) end
    resultHooks[#resultHooks + 1] = fn
end

-- Для стендов: сбросить всё (определения остаются).
function abilities.v2._reset()
    state, casts, seen, seenOrder, journal, resultHooks, backend = {}, {}, {}, {}, {}, {}, {}
    castSeq = 0
end
