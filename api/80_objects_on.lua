-- objects.on — подписки на жизнь и изменения объектов вместо полного objects.list() каждый такт.
-- Дополняет таблицу objects (20_objects.lua) и стоит на objects.id (78_objid.lua) и events (59_events.lua).
--
--   local sub = objects.onSpawn("peasant", function(snap, ctx) end)       -- фильтр-строка = sid
--   objects.onSpawn({ sid = "peasant", player = 0 }, fn, { once = true, owner = "my_mod", priority = 5, group = "wave" })
--   objects.onDestroy(fn)                      -- объект ушёл из мира (хендл уже недействителен)
--   objects.onDeath({ kind = "unit" }, fn)     -- умер (анимация смерти началась, хендл ещё жив)
--   objects.onMove(fn [, { throttle = 0.25, distance = 0.5 }])            fn(snap, old, new, ctx), old/new = {x=,z=}
--   objects.onStateChange(fn)                                             fn(snap, oldState, newState, ctx)
--   objects.watch(object, { "health", "position", "state" }, fn [, { interval = 0.25 }])   fn(snap, changes, ctx)
--   objects.on("unit.death", filter, fn, opts)  -- общий вид; имена: unit.spawn|death|destroy, building.spawn|death|destroy,
--                                                  object.state, object.position
--   objects.off(sub); objects.offOwner("my_mod"); objects.offGroup("wave")
--   objects.track(handle)                       -- взять под наблюдение объект, который появился до подписки
--
-- Фильтр: sid / type (имя типа, строка или список; без учёта регистра), player (число или список), kind ("unit"|"building").
-- Колбэк получает ОБЫЧНУЮ копию состояния (snap = { id, handle, sid, kind, player, x, z, hp, state, born, alive }),
-- а не ссылку на объект; для destroy это последнее известное состояние. ctx = { event, type, seq, tick, kind }.
-- tick — игровое время в секундах (native.GetGameTime).
--
-- ПОРЯДОК И БЕЗОПАСНОСТЬ.
--   * Колбэки зовутся из game.tick / событий игры (главный поток), не из чужих потоков. События ставятся в очередь
--     в порядке прихода; колбэк, который сам порождает события, их не вложит, а добавит в очередь. Больше
--     MAX_DRAIN (4096) событий за один разбор — остаток отброшен с предупреждением (защита от бесконечных цепочек).
--   * Порядок подписчиков: priority по убыванию, затем порядок подписки. Не pairs.
--   * После каждого колбэка (кроме destroy) проверяется, что объект жив; если нет — остальные подписчики этого
--     события его не видят (придёт destroy).
--   * Ошибка колбэка пишется в лог; 20 ошибок подряд — подписка отключается.
--   * Подписки глобальны (переживают партию) — это правило мода; привязанные к объекту (watch) снимаются
--     при его уничтожении и на game.end/game.menu.
--
-- СТОИМОСТЬ. spawn/death/destroy — бесплатны (события игры). move/state/watch опрашивают объекты: не больше
-- objects.onConfig.budget (50) объектов за такт, по кругу, только тех, что видел spawn (или objects.track);
-- у объекта, не подходящего ни под один фильтр, нативы не зовутся. Частоту onMove ограничивают
-- throttle (секунды игрового времени) и distance. Начальные объекты карты: objects.track(h) или opts.scan = true
-- (одноразовый обход objects.list — тяжёлый, только по явной просьбе).
--
-- Сторона: везде (чтение). Подписки не меняют мир. Не проверено в игре.

objects.onConfig = { budget = 50, moveInterval = 0.25, moveDistance = 0.5, watchInterval = 0.25 }

local MAX_DRAIN, MAX_ERRORS = 4096, 20

local subs = {}          -- [n] = sub
local subSeq = 0
local sorted = nil       -- кэш отсортированного списка подписок
local recs = {}          -- [id] = rec (последнее известное состояние)
local order = {}         -- id по возрастанию
local cursor = 1
local queue, draining, evSeq = {}, false, 0
local started = false
local tickSub = nil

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

local function lowerList(v)
    if v == nil then return nil end
    local set = {}
    if type(v) == "table" then
        for _, x in ipairs(v) do set[tostring(x):lower()] = true end
    else
        set[tostring(v):lower()] = true
    end
    return set
end

local function numList(v)
    if v == nil then return nil end
    local set = {}
    if type(v) == "table" then
        for _, x in ipairs(v) do set[tonumber(x)] = true end
    else
        set[tonumber(v)] = true
    end
    return set
end

local function makeFilter(f)
    if f == nil then return {} end
    if type(f) == "string" then return { sid = lowerList(f) } end
    if type(f) ~= "table" then error("objects.on: filter must be a sid string or a table", 3) end
    local kind = f.kind
    if kind ~= nil and kind ~= "unit" and kind ~= "building" then
        error("objects.on: filter.kind must be 'unit' or 'building'", 3)
    end
    return { sid = lowerList(f.sid or f.type), player = numList(f.player), kind = kind }
end

local function matches(sub, rec)
    local f = sub.filter
    if f.kind and rec.kind and f.kind ~= rec.kind then return false end
    if f.sid and not (rec.sid and f.sid[rec.sid:lower()]) then return false end
    if f.player and not f.player[rec.player] then return false end
    return true
end

local function snapshot(rec, alive)
    return { id = rec.id, handle = rec.handle, sid = rec.sid, kind = rec.kind, player = rec.player,
             x = rec.x, z = rec.z, hp = rec.hp, state = rec.state, born = rec.born, alive = alive ~= false }
end

local function sortedSubs()
    if sorted then return sorted end
    sorted = {}
    for _, s in pairs(subs) do sorted[#sorted + 1] = s end
    table.sort(sorted, function(a, b)
        if a.priority ~= b.priority then return a.priority > b.priority end
        return a.n < b.n
    end)
    return sorted
end

local function removeSub(n)
    local s = subs[n]
    if not s then return false end
    s.active = false
    subs[n] = nil
    sorted = nil
    return true
end

-- ---------- чтение полей ----------

local function readPos(h)
    local ok, x, z = pcall(objects.pos, h)
    if ok and x ~= nil then return x, z end
    return nil
end

local function readState(h)
    local ok, v = pcall(function() return native.GetGameObjectStateNameByHandle(h) end)
    if ok and v ~= nil then return tostring(v) end
    return nil
end

local function readHp(h)
    local ok, v = pcall(objects.get, h, "hp")
    if ok then return v end
    return nil
end

local function readPlayer(h)
    local ok, v = pcall(objects.get, h, "pl")
    if ok then return v end
    return nil
end

-- ---------- очередь и доставка ----------

local function fireSub(s, ev)
    if not s.active then return end
    local rec = ev.rec
    local ctx = { event = ev.name, type = ev.type, seq = ev.seq, tick = ev.tick, kind = rec.kind }
    local snap = snapshot(rec, ev.type ~= "destroy")
    local ok, err
    if ev.type == "position" then
        local last = s.last[rec.id]
        local now = ev.tick
        local old = last and { x = last.x, z = last.z } or ev.old
        if last then
            if now - last.t < s.throttle then
                s.pending[rec.id] = { x = ev.new.x, z = ev.new.z }   -- дошлём, когда пройдёт пауза: конечная точка не теряется
                return
            end
            local dx, dz = ev.new.x - last.x, ev.new.z - last.z
            if dx * dx + dz * dz < s.distance * s.distance then return end
        end
        s.last[rec.id] = { t = now, x = ev.new.x, z = ev.new.z }
        ok, err = pcall(s.fn, snap, old, { x = ev.new.x, z = ev.new.z }, ctx)
    elseif ev.type == "state" then
        ok, err = pcall(s.fn, snap, ev.old, ev.new, ctx)
    else
        ok, err = pcall(s.fn, snap, ctx)
    end
    if s.once then removeSub(s.n) end
    if ok then
        s.errors = 0
    else
        s.errors = s.errors + 1
        say("warn", "objects.on: callback '" .. ev.name .. "' (owner " .. tostring(s.owner) .. ") failed: " .. tostring(err))
        if s.errors >= MAX_ERRORS then
            removeSub(s.n)
            say("warn", "objects.on: subscription " .. s.n .. " disabled after " .. MAX_ERRORS .. " errors in a row")
        end
    end
end

local function deliver(ev)
    for _, s in ipairs(sortedSubs()) do
        if s.active and s.types[ev.type] and matches(s, ev.rec) then
            -- объект умер посреди разбора события — остальным подписчикам он уже не виден
            if ev.type ~= "destroy" and ev.rec.handle and objects.alive and not objects.alive(ev.rec.handle) then
                break
            end
            fireSub(s, ev)
        end
    end
end

local function drain()
    if draining then return end
    draining = true
    local count = 0
    local i = 1
    while i <= #queue do
        count = count + 1
        if count > MAX_DRAIN then
            say("warn", "objects.on: more than " .. MAX_DRAIN .. " events in one pass (callback loop?), rest dropped")
            break
        end
        -- одно битое событие не должно навсегда выключать доставку: draining остался бы true
        local ok, err = pcall(deliver, queue[i])
        if not ok then say("warn", "objects.on: event dropped: " .. tostring(err)) end
        i = i + 1
    end
    queue = {}
    draining = false
end

local function emit(type_, rec, extra)
    evSeq = evSeq + 1
    local ev = { type = type_, rec = rec, seq = evSeq, tick = gtime(),
                 name = (type_ == "state" or type_ == "position") and ("object." .. type_) or ((rec.kind or "object") .. "." .. type_) }   -- kind неизвестен у объектов из track/scan
    if extra then for k, v in pairs(extra) do ev[k] = v end end
    queue[#queue + 1] = ev
    drain()
end

-- ---------- реестр объектов ----------

local function adopt(h, sid, kind)
    local id = objects.idOf(h) or objects.id(h)
    if not id then return nil end
    local rec = recs[id]
    if rec then return rec end
    local x, z = readPos(h)
    rec = { id = id, handle = h, sid = sid, kind = kind, player = readPlayer(h), x = x, z = z,
            hp = readHp(h), state = nil, born = gtime() }
    recs[id] = rec
    order[#order + 1] = id
    return rec
end

local function compact()
    local out = {}
    for _, id in ipairs(order) do if recs[id] then out[#out + 1] = id end end
    order = out
    if cursor > #order then cursor = 1 end
end

-- Нужен ли опрос: есть подписки на position/state или наблюдатели.
local function needPolling()
    for _, s in pairs(subs) do
        if s.types.position or s.types.state or s.watch then return true end
    end
    return false
end

local function pollObject(rec, now)
    local h = rec.handle
    if not objects.alive(h) then return end
    local wantPos, wantState = false, false
    for _, s in ipairs(sortedSubs()) do
        if not s.watch and s.active and matches(s, rec) then
            if s.types.position then wantPos = true end
            if s.types.state then wantState = true end
        end
    end
    if wantPos then
        local x, z = readPos(h)
        if x and (rec.x == nil or (x - rec.x) ^ 2 + (z - rec.z) ^ 2 > 1e-4) then
            local old = { x = rec.x, z = rec.z }
            rec.x, rec.z = x, z
            if old.x ~= nil then emit("position", rec, { old = old, new = { x = x, z = z } }) end
        end
    end
    if wantState then
        local st = readState(h)
        if st ~= nil then
            if rec.state ~= nil and st ~= rec.state then
                local old = rec.state
                rec.state = st
                emit("state", rec, { old = old, new = st })
            else
                rec.state = st
            end
        end
    end
end

local WATCH_READ = {
    health = function(h) return readHp(h) end,
    position = function(h) local x, z = readPos(h) if x then return { x = x, z = z } end end,
    state = function(h) return readState(h) end,
}

local function sameValue(a, b)
    if type(a) == "table" and type(b) == "table" then return a.x == b.x and a.z == b.z end
    return a == b
end

local function pollWatch(s, now)
    if now < s.nextAt then return end
    s.nextAt = now + s.interval
    local h = objects.byId(s.target)
    if not h then removeSub(s.n) return end
    local changes, any = {}, false
    for _, f in ipairs(s.fields) do
        local reader = WATCH_READ[f] or function(hh) local ok, v = pcall(objects.get, hh, f) return ok and v or nil end
        local v = reader(h)
        if s.seen[f] and not sameValue(s.last[f], v) then
            changes[f] = { old = s.last[f], new = v }
            any = true
        end
        s.last[f], s.seen[f] = v, true
    end
    if any then
        local rec = recs[s.target] or { id = s.target, handle = h }
        evSeq = evSeq + 1
        local ctx = { event = "object.watch", type = "watch", seq = evSeq, tick = now, kind = rec.kind }
        local ok, err = pcall(s.fn, snapshot(rec), changes, ctx)
        if not ok then
            s.errors = s.errors + 1
            say("warn", "objects.watch: callback failed: " .. tostring(err))
            if s.errors >= MAX_ERRORS then removeSub(s.n) end
        else
            s.errors = 0
        end
    end
end

-- Отложенные из-за throttle позиции: доставляем, когда пауза прошла.
local function flushPending(now)
    local list = {}
    for _, s in pairs(subs) do if s.pending and next(s.pending) then list[#list + 1] = s end end
    table.sort(list, function(a, b) return a.n < b.n end)
    for _, s in ipairs(list) do
        local ids = {}
        for id in pairs(s.pending) do ids[#ids + 1] = id end
        table.sort(ids, function(a, b) return (objects.idNumber(a) or 0) < (objects.idNumber(b) or 0) end)
        for _, id in ipairs(ids) do
            local rec, last = recs[id], s.last[id]
            if not rec then
                s.pending[id] = nil
            elseif not last or now - last.t >= s.throttle then
                local p = s.pending[id]
                s.pending[id] = nil
                evSeq = evSeq + 1
                fireSub(s, { type = "position", name = "object.position", rec = rec, seq = evSeq, tick = now,
                             old = { x = rec.x, z = rec.z }, new = { x = rec.x or p.x, z = rec.z or p.z } })
            end
        end
    end
end

local function onTick()
    local now = gtime()
    flushPending(now)
    -- наблюдатели: порядок по номеру подписки
    local ws = {}
    for _, s in pairs(subs) do if s.watch then ws[#ws + 1] = s end end
    table.sort(ws, function(a, b) return a.n < b.n end)
    for _, s in ipairs(ws) do if s.active then pollWatch(s, now) end end
    -- по кругу: не больше budget объектов за такт
    local budget = objects.onConfig.budget
    local n = #order
    if n > 0 then
        local polled = 0
        local guard = n
        while polled < budget and guard > 0 do
            guard = guard - 1
            if cursor > #order then cursor = 1 end
            local id = order[cursor]
            cursor = cursor + 1
            local rec = recs[id]
            if rec then
                pollObject(rec, now)
                polled = polled + 1
            end
        end
    end
    if not needPolling() and tickSub then
        events.off(tickSub)
        tickSub = nil
    end
end

local function ensureStarted()
    if not started then
        started = true
        objects._ensureEvents()    -- порядок важен: ID раздаёт objid раньше нашего обработчика
        local function onSpawn(kind)
            return function(_, h, base)
                h = math.tointeger(tonumber(h))
                if not h then return end
                local rec = adopt(h, base and tostring(base) or nil, kind)
                if rec then emit("spawn", rec) end
            end
        end
        local function onDeath(kind)
            return function(_, h)
                local id = objects.idOf(h)
                local rec = id and recs[id] or adopt(math.tointeger(tonumber(h)) or 0, nil, kind)
                if rec then
                    local hp = readHp(h)
                    if hp ~= nil then rec.hp = hp end
                    emit("death", rec)
                end
            end
        end
        events.on("unit.spawn", onSpawn("unit"))
        events.on("building.spawn", onSpawn("building"))
        events.on("unit.death", onDeath("unit"))
        events.on("building.death", onDeath("building"))
        objects._onForget(function(id)
            local rec = recs[id]
            for n, s in pairs(subs) do
                s.last[id] = nil
                if s.pending then s.pending[id] = nil end
                if s.target == id then removeSub(n) end
            end
            if rec then
                recs[id] = nil
                emit("destroy", rec)
                if #order > 64 and #order > 2 * (function() local c = 0 for _ in pairs(recs) do c = c + 1 end return c end)() then
                    compact()
                end
            end
        end)
        objects._onReset(function()
            recs, order, cursor, queue = {}, {}, 1, {}
            for n, s in pairs(subs) do
                s.last, s.pending = {}, {}
                if s.watch then removeSub(n) end
            end
        end)
    end
end

local function ensureTick()
    if tickSub or not needPolling() then return end
    tickSub = events.on("game.tick", function() onTick() end)
end

-- ---------- подписки ----------

local EVENT_TYPES = {
    ["unit.spawn"] = { "spawn", "unit" }, ["building.spawn"] = { "spawn", "building" },
    ["unit.death"] = { "death", "unit" }, ["building.death"] = { "death", "building" },
    ["unit.destroy"] = { "destroy", "unit" }, ["building.destroy"] = { "destroy", "building" },
    ["object.state"] = { "state" }, ["object.position"] = { "position" },
}

local function subscribe(types, filter, fn, opts, kindLock)
    if type(fn) ~= "function" then error("objects.on: callback must be a function", 3) end
    opts = opts or {}
    if type(opts) ~= "table" then error("objects.on: opts must be a table", 3) end
    ensureStarted()
    local f = makeFilter(filter)
    if kindLock then
        if f.kind and f.kind ~= kindLock then error("objects.on: filter.kind contradicts the event name", 3) end
        f.kind = kindLock
    end
    subSeq = subSeq + 1
    local cfg = objects.onConfig
    local s = { n = subSeq, types = types, filter = f, fn = fn, once = opts.once == true,
                owner = opts.owner, group = opts.group, priority = tonumber(opts.priority) or 0,
                throttle = tonumber(opts.throttle) or cfg.moveInterval,
                distance = tonumber(opts.distance) or cfg.moveDistance,
                active = true, errors = 0, last = {}, pending = {} }
    subs[subSeq] = s
    sorted = nil
    if opts.scan == true then
        for _, h in ipairs(objects.list()) do objects.track(h) end
    end
    ensureTick()
    return subSeq
end

-- Принять (filter, fn, opts) или (fn, opts) — фильтр можно опустить.
local function args(a, b, c)
    if type(a) == "function" then return nil, a, b end
    return a, b, c
end

function objects.on(name, filter, fn, opts)
    local spec = EVENT_TYPES[name]
    if not spec then
        error("objects.on: unknown event '" .. tostring(name) .. "' (unit|building.spawn|death|destroy, object.state, object.position)", 2)
    end
    filter, fn, opts = args(filter, fn, opts)
    return subscribe({ [spec[1]] = true }, filter, fn, opts, spec[2])
end

function objects.onSpawn(a, b, c) local f, fn, o = args(a, b, c) return subscribe({ spawn = true }, f, fn, o) end
function objects.onDestroy(a, b, c) local f, fn, o = args(a, b, c) return subscribe({ destroy = true }, f, fn, o) end
function objects.onDeath(a, b, c) local f, fn, o = args(a, b, c) return subscribe({ death = true }, f, fn, o) end
function objects.onMove(a, b, c) local f, fn, o = args(a, b, c) return subscribe({ position = true }, f, fn, o) end
function objects.onStateChange(a, b, c) local f, fn, o = args(a, b, c) return subscribe({ state = true }, f, fn, o) end

function objects.watch(object, fields, fn, opts)
    if type(fn) ~= "function" then error("objects.watch: callback must be a function", 2) end
    if type(fields) == "string" then fields = { fields } end
    if type(fields) ~= "table" or #fields == 0 then error("objects.watch: fields must be a non-empty list", 2) end
    ensureStarted()
    opts = opts or {}
    local id
    if type(object) == "string" then id = object else id = objects.id(object) end
    if not id or not objects.byId(id) then return nil, "dead_object" end
    subSeq = subSeq + 1
    local s = { n = subSeq, types = {}, filter = {}, fn = fn, watch = true, target = id,
                fields = {}, owner = opts.owner, group = opts.group, priority = 0,
                interval = tonumber(opts.interval) or objects.onConfig.watchInterval,
                nextAt = 0, active = true, errors = 0, last = {}, seen = {}, throttle = 0, distance = 0 }
    for i, f in ipairs(fields) do s.fields[i] = tostring(f) end
    subs[subSeq] = s
    sorted = nil
    ensureTick()
    return subSeq
end

-- Принудительно взять объект под наблюдение (появился до подписки). Возвращает id или nil.
function objects.track(h)
    ensureStarted()
    h = math.tointeger(tonumber(h))
    if not h then return nil end
    local rec = adopt(h, nil, nil)
    if rec and not rec.sid then
        -- sid неизвестен: берём из TObj, если читается (не проверено в игре)
        local ok, v = pcall(objects.get, h, "sid")
        if ok and type(v) == "string" then rec.sid = v end
    end
    return rec and rec.id or nil
end

function objects.off(sub)
    local removed = removeSub(sub)
    if tickSub and not needPolling() then events.off(tickSub) tickSub = nil end
    return removed
end

local function offWhere(pred)
    local n = 0
    for k, s in pairs(subs) do
        if pred(s) then removeSub(k) n = n + 1 end
    end
    if tickSub and not needPolling() then events.off(tickSub) tickSub = nil end
    return n
end

function objects.offOwner(owner) return offWhere(function(s) return s.owner == owner end) end
function objects.offGroup(group) return offWhere(function(s) return s.group == group end) end

-- Отладка и инспектор: сколько подписок / объектов под наблюдением.
function objects.subscriptions()
    local list = {}
    for _, s in ipairs(sortedSubs()) do
        local types = {}
        for t in pairs(s.types) do types[#types + 1] = t end
        table.sort(types)
        list[#list + 1] = { n = s.n, types = types, owner = s.owner, group = s.group, priority = s.priority,
                            watch = s.watch == true, target = s.target }
    end
    local tracked = 0
    for _ in pairs(recs) do tracked = tracked + 1 end
    return list, tracked
end

-- Последнее известное состояние объекта под наблюдением (копия) или nil, если его не видели.
-- Нужен тем, кому надо знать kind/sid/player без чтения памяти (abilities.v2).
function objects.snapshotOf(obj)
    local id
    if type(obj) == "string" then id = obj else id = objects.idOf(obj) end
    local rec = id and recs[id]
    return rec and snapshot(rec) or nil
end
