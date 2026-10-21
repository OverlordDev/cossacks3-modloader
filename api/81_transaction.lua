-- world.transaction — связка игровых действий «всё или ничего» (насколько это вообще возможно).
-- Дополняет таблицу world (27_world.lua); опирается на components (79) и objects.id (78).
--
--   local result = world.transaction(function(tx)
--       tx.requireResource(player, "gold", 500)          -- проверка (ничего не меняет)
--       tx.removeResource(player, "gold", 500)           -- обратимо
--       local rocket = tx.spawn{ race = "rocket", base = "projectile", x = 100, z = 50 }   -- обратимо
--       tx.addComponent(rocket, "guided", { owner = player })                              -- обратимо
--       tx.applyDamage(target, 300)                      -- НЕОБРАТИМО: исполняется только в фазе commit
--       tx.afterCommit(function() end)                   -- после успеха; при откате не вызывается
--       return rocket
--   end, { label = "airstrike", mod = "my_mod", player = 0, side = "server" })
--   -- result = { ok, status, id, label, reason, error, value, tick, ops, undone, undo_failed, applied, post_errors }
--
-- ДВЕ ФАЗЫ.
--   1. prepare: функция работает; обратимые действия выполняются СРАЗУ (чтобы следующий шаг видел результат —
--      хендл созданного объекта, остаток ресурса) и записываются с «отменой»; необратимые только проверяются
--      и ставятся в очередь.
--   2. commit: очередь необратимых выполняется по порядку; затем afterCommit-колбэки (изолированы pcall).
-- Ошибка в prepare или tx.fail(...) -> откат обратимых в обратном порядке, необратимые не исполняются: status
-- "rolled_back". Отмена, которая сама не удалась, или необратимое действие, упавшее ПОСЛЕ другого уже
-- применённого, -> status "partial_failure" с подробным отчётом: полного отката здесь нет, и мы этого не прячем.
--
-- ЧТО ОБРАТИМО.  removeResource/addResource (обратным списанием), spawn (world.destroyNow без смертей — но другие
-- подписчики unit.spawn уже могли среагировать), addComponent/setComponent/removeComponent (прежние данные),
-- addStatus (status.remove; прежний одноимённый эффект не восстанавливается — отмечено в отчёте),
-- tx.reversible(label, do, undo) — своё. НЕОБРАТИМО: applyDamage, tx.irreversible(label, fn).
-- Сетевые события, уже отправленные в игру, откатить нельзя — они попадают в журнал (world.transaction.log()).
--
-- ЗАЩИТА. Клиент (нет game.exec) -> ошибка. Вложенная транзакция -> результат status "rejected",
-- reason "nested_transaction". tx после завершения мёртв (ошибка "transaction is finished"): повторный commit,
-- вызов после отката и «подвешенные» колбэки невозможны. Свои действия tx не выполняет из чужого потока.
--
-- Сторона: server/shared. ID транзакции "tx<N>" — счётчик, одинаковый у всех машин, если вызовы одинаковы (lockstep).
-- Подмена обработчиков: world.transaction.link{ resources = {get=, add=}, spawn=, destroy=, damage=, status = {add=, remove=} }.
-- Не проверено в игре.

world = world or {}

local backend = {}     -- подмены (link)
local journal = {}     -- кольцо последних результатов
local JOURNAL_MAX = 64
local seq = 0
local active = false
local finishHooks = {}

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

-- ---------- умолчательные реализации ----------

local function defaultResources()
    local r = backend.resources
    if r then return r end
    if economy and economy.get and economy.add then
        return { get = economy.get, add = economy.add }
    end
    return nil
end

local DAMAGE_CODE = [[
var s : String = ML_ARG;
var p, h, d, src : Integer;
p := StrPos('|', s); h := StrToInt(SubStr(s, 1, p-1)); s := SubStr(s, p+1, StrLength(s)-p);
p := StrPos('|', s); d := StrToInt(SubStr(s, 1, p-1)); s := SubStr(s, p+1, StrLength(s)-p);
src := StrToInt(s);
_misc_DoDamage(src, h, d, -1, 0);]]

local function defaultDamage(target, amount, source)
    if backend.damage then return backend.damage(target, amount, source) end
    game.exec(DAMAGE_CODE, table.concat({ target, amount, source or 0 }, "|"))
end

-- ---------- абортирование ----------

local ABORT = {}
local function abort(reason, detail)
    error(setmetatable({ reason = reason, detail = detail }, ABORT), 0)
end

local function num(v, name)
    local n = tonumber(v)
    if not n or n ~= n or n == math.huge or n == -math.huge then
        abort("bad_argument", name .. " must be a finite number")
    end
    return n
end

local function handleOf(obj, name)
    local h
    if type(obj) == "string" then h = objects.byId(obj) else h = math.tointeger(tonumber(obj)) end
    if not h or h == 0 then abort("dead_object", name .. ": no such object") end
    if objects.alive and not objects.alive(h) then abort("dead_object", name .. ": object is not alive") end
    return h
end

-- ---------- сама транзакция ----------

local function newTx(meta)
    local self = { ops = {}, queue = {}, post = {}, onRollback = {}, state = "open" }
    local api = {}

    local function live(where)
        if self.state ~= "open" then
            error("world.transaction: transaction is finished (" .. self.state .. "): tx." .. where .. " after commit/rollback", 3)
        end
    end

    local function record(op, kind, extra)
        local entry = { n = #self.ops + 1, op = op, kind = kind, state = kind == "reversible" and "done" or "queued" }
        if extra then for k, v in pairs(extra) do entry[k] = v end end
        self.ops[#self.ops + 1] = entry
        return entry
    end

    -- Обратимое действие: do_ выполняется сейчас, undo_ — при откате.
    local function reversible(op, do_, undo_, extra)
        local entry = record(op, "reversible", extra)
        local ok, res = pcall(do_)
        if not ok then
            entry.state = "failed"
            error(res, 0)
        end
        entry.undo = undo_
        return res
    end

    api.id, api.label = meta.id, meta.label

    function api.fail(reason, detail)
        live("fail")
        abort(tostring(reason or "failed"), detail)
    end

    function api.requireResource(player, res, amount)
        live("requireResource")
        amount = num(amount, "amount")
        local r = defaultResources() or abort("no_resource_backend", "economy is not linked (economy.link) and no link{resources=}")
        local have = tonumber(r.get(player, res)) or 0
        record("requireResource", "check", { state = "ok", player = player, res = res, amount = amount })
        if have < amount then abort("insufficient_resource", res .. ": have " .. have .. ", need " .. amount) end
        return have
    end

    function api.removeResource(player, res, amount)
        live("removeResource")
        amount = num(amount, "amount")
        if amount < 0 then abort("bad_argument", "amount must be >= 0") end
        local r = defaultResources() or abort("no_resource_backend", "economy is not linked")
        reversible("removeResource", function()
            if r.add(player, res, -amount) == false then abort("insufficient_resource", res .. ": need " .. amount) end
        end, function()
            if r.add(player, res, amount) == false then error("cannot give back " .. amount .. " " .. tostring(res)) end
        end, { player = player, res = res, amount = amount })
    end

    function api.addResource(player, res, amount)
        live("addResource")
        amount = num(amount, "amount")
        local r = defaultResources() or abort("no_resource_backend", "economy is not linked")
        reversible("addResource", function()
            if r.add(player, res, amount) == false then abort("resource_rejected", res) end
        end, function()
            if r.add(player, res, -amount) == false then error("cannot take back " .. amount .. " " .. tostring(res)) end
        end, { player = player, res = res, amount = amount })
    end

    function api.spawn(spec)
        live("spawn")
        if type(spec) ~= "table" then abort("bad_argument", "spawn: pass { race, base, x, z }") end
        local spawnFn = backend.spawn or world.spawn
        local created
        local createdId
        reversible("spawn", function()
            created = spawnFn(spec)
            if not created then abort("spawn_failed", "the game refused to create the object") end
            createdId = objects.id(created)
        end, function()
            -- хендл мог достаться другому объекту: убираем только если за ним всё ещё НАШ объект
            local killFn = backend.destroy or world.destroyNow
            if createdId and objects.byId(createdId) == created then
                killFn(created)
                objects.forget(created)
            end
        end, { base = spec.base, note = "spawn events were already visible to subscribers" })
        return created
    end

    function api.addComponent(obj, name, data, opts)
        live("addComponent")
        local id = type(obj) == "string" and obj or objects.id(obj)    -- отмена идёт по ID, не по хендлу
        local ok, why = components.add(obj, name, data, opts)
        record("addComponent", "reversible", { component = name })
        local entry = self.ops[#self.ops]
        if not ok then entry.state = "failed" abort("component_" .. tostring(why), name) end
        entry.undo = function() if id then components.remove(id, name) end end
        return true
    end

    function api.setComponent(obj, name, field, value)
        live("setComponent")
        local before = components.copy(obj, name)
        if not before then abort("no_component", name) end
        local id = type(obj) == "string" and obj or objects.id(obj)
        reversible("setComponent", function()
            local ok, why = components.set(obj, name, field, value)
            if not ok then abort("component_" .. tostring(why), name) end
        end, function()
            if id then components.update(id, name, { [field] = before[field] }) end
        end, { component = name, field = field })
        return true
    end

    function api.removeComponent(obj, name)
        live("removeComponent")
        local before = components.copy(obj, name)
        if not before then abort("no_component", name) end
        local id = type(obj) == "string" and obj or objects.id(obj)
        reversible("removeComponent", function()
            components.remove(obj, name)
        end, function()
            if id then components.add(id, name, before) end
        end, { component = name })
        return true
    end

    function api.addStatus(obj, name, spec)
        live("addStatus")
        local h = handleOf(obj, "addStatus")
        local hadBefore = status and status.has and status.has(h, name)
        local statusBackend = backend.status or status
        local hid = objects.id(h)
        reversible("addStatus", function()
            statusBackend.add(h, name, spec)
        end, function()
            if hid and objects.byId(hid) == h then statusBackend.remove(h, name) end
        end, { status = name, note = hadBefore and "an effect with this name existed and is not restored" or nil })
        return true
    end

    -- Своё обратимое действие.
    function api.reversible(label, do_, undo_)
        live("reversible")
        if type(do_) ~= "function" or type(undo_) ~= "function" then abort("bad_argument", "reversible: do and undo must be functions") end
        return reversible(tostring(label), do_, undo_)
    end

    -- Необратимое: проверяем аргументы сейчас, исполняем в commit.
    function api.applyDamage(target, amount, source)
        live("applyDamage")
        local h = handleOf(target, "applyDamage")
        amount = math.tointeger(num(amount, "amount")) or abort("bad_argument", "damage must be an integer")
        if amount < 0 then abort("bad_argument", "damage must be >= 0") end
        local entry = record("applyDamage", "irreversible", { target = h, amount = amount })
        local targetId = objects.id(h)
        self.queue[#self.queue + 1] = { entry = entry, run = function()
            -- к моменту commit хендл мог освободиться и достаться другому объекту
            if not targetId or objects.byId(targetId) ~= h then error("target died before commit") end
            defaultDamage(h, amount, source)
        end }
    end

    function api.irreversible(label, fn)
        live("irreversible")
        if type(fn) ~= "function" then abort("bad_argument", "irreversible: fn must be a function") end
        local entry = record(tostring(label), "irreversible")
        self.queue[#self.queue + 1] = { entry = entry, run = fn }
    end

    function api.afterCommit(fn)
        live("afterCommit")
        if type(fn) ~= "function" then abort("bad_argument", "afterCommit: fn must be a function") end
        self.post[#self.post + 1] = fn
    end

    function api.onRollback(fn)
        live("onRollback")
        if type(fn) ~= "function" then abort("bad_argument", "onRollback: fn must be a function") end
        self.onRollback[#self.onRollback + 1] = fn
    end

    -- Список операций на данный момент (копия; для отладки).
    function api.ops()
        local out = {}
        for i, e in ipairs(self.ops) do out[i] = { n = e.n, op = e.op, kind = e.kind, state = e.state } end
        return out
    end

    return api, self
end

-- Откат обратимых в обратном порядке. Возвращает undone, failed, список ошибок.
local function rollback(self)
    local undone, failed, errs = 0, 0, {}
    for i = #self.ops, 1, -1 do
        local e = self.ops[i]
        if e.kind == "reversible" and e.state == "done" and e.undo then
            local ok, err = pcall(e.undo)
            if ok then e.state = "undone" undone = undone + 1
            else
                e.state = "undo_failed"
                failed = failed + 1
                errs[#errs + 1] = { n = e.n, op = e.op, error = tostring(err) }
            end
        end
        e.undo = nil
    end
    return undone, failed, errs
end

local function cleanOps(self)
    local out = {}
    for i, e in ipairs(self.ops) do
        out[i] = { n = e.n, op = e.op, kind = e.kind, state = e.state, component = e.component,
                   res = e.res, amount = e.amount, player = e.player, note = e.note }
    end
    return out
end

local function remember(result)
    journal[#journal + 1] = result
    if #journal > JOURNAL_MAX then table.remove(journal, 1) end
    for _, fn in ipairs(finishHooks) do
        local ok, err = pcall(fn, result)
        if not ok then say("warn", "world.transaction: finish hook failed: " .. tostring(err)) end
    end
    local line = ("tx %s [%s] %s%s"):format(result.id, tostring(result.label), result.status,
        result.reason and (" (" .. result.reason .. ")") or "")
    if result.status == "partial_failure" then say("warn", "world.transaction: " .. line) else say("info", line) end
end

local function run(fn, opts)
    if not game.exec then
        error("world.transaction: server/shared only (clients cannot change the game; send a request to the host)", 3)
    end
    if not game.isInGame() then error("world.transaction: no active game", 3) end
    if type(fn) ~= "function" then error("world.transaction: first argument must be a function(tx)", 3) end
    opts = opts or {}
    if type(opts) ~= "table" then error("world.transaction: opts must be a table", 3) end
    if opts.side ~= nil and opts.side ~= "server" and opts.side ~= "shared" then
        error("world.transaction: opts.side must be 'server' or 'shared'", 3)
    end

    seq = seq + 1
    local meta = { id = "tx" .. seq, label = tostring(opts.label or "tx"), side = opts.side or "shared",
                   mod = opts.mod, player = opts.player, tick = gtime() }
    local result = { id = meta.id, label = meta.label, side = meta.side, mod = meta.mod, player = meta.player,
                     tick = meta.tick, ok = false }

    if active then
        result.status, result.reason = "rejected", "nested_transaction"
        result.ops, result.undone, result.undo_failed, result.applied = {}, 0, 0, 0
        remember(result)
        return result
    end
    active = true

    local tx, self = newTx(meta)
    local ok, value = pcall(fn, tx)
    local fatal = nil
    if not ok then
        fatal = value
    else
        -- commit: необратимые по порядку
        self.state = "committing"
    end

    local applied = 0
    if ok then
        for _, item in ipairs(self.queue) do
            local okRun, err = pcall(item.run)
            if okRun then
                item.entry.state = "applied"
                applied = applied + 1
            else
                item.entry.state = "failed"
                fatal = setmetatable({ reason = "commit_failed", detail = item.entry.op .. ": " .. tostring(err) }, ABORT)
                break
            end
        end
        for _, item in ipairs(self.queue) do
            if item.entry.state == "queued" then item.entry.state = "skipped" end
        end
        ok = fatal == nil
    else
        for _, item in ipairs(self.queue) do item.entry.state = "skipped" end
    end

    self.state = ok and "committed" or "rolled_back"
    if ok then
        result.ok, result.status, result.value = true, "committed", value
        result.undone, result.undo_failed, result.applied = 0, 0, applied
        result.post_errors = {}
        for _, fn2 in ipairs(self.post) do
            local okPost, err = pcall(fn2, result)
            if not okPost then
                result.post_errors[#result.post_errors + 1] = tostring(err)
                say("warn", "world.transaction " .. meta.id .. ": afterCommit failed: " .. tostring(err))
            end
        end
    else
        local undone, failed, errs = rollback(self)
        if getmetatable(fatal) == ABORT then
            result.reason, result.detail = fatal.reason, fatal.detail
        else
            result.reason, result.error = "error", tostring(fatal)
        end
        result.undone, result.undo_failed, result.applied = undone, failed, applied
        result.undo_errors = errs
        if failed > 0 or applied > 0 then
            result.status = "partial_failure"      -- часть уже не вернуть: либо отмена не удалась, либо необратимое применено
        else
            result.status = "rolled_back"
        end
        for _, fn2 in ipairs(self.onRollback) do
            local okCb, err = pcall(fn2, result)
            if not okCb then say("warn", "world.transaction " .. meta.id .. ": onRollback failed: " .. tostring(err)) end
        end
    end
    result.ops = cleanOps(self)
    active = false
    remember(result)
    return result
end

world.transaction = setmetatable({}, {
    __call = function(_, fn, opts) return run(fn, opts) end,
    __metatable = "world.transaction: locked",
})

-- Подменить обработчики (resources / spawn / destroy / damage / status).
function world.transaction.link(t)
    if type(t) ~= "table" then error("world.transaction.link: pass a table", 2) end
    for k, v in pairs(t) do backend[k] = v end
end

-- Последние результаты (копии ссылок на таблицы результатов; не менять).
function world.transaction.log() return journal end

-- Подписка на завершение любой транзакции (журнал, Desync Watchdog). Возвращает токен.
function world.transaction.onFinish(fn)
    if type(fn) ~= "function" then error("world.transaction.onFinish: fn must be a function", 2) end
    finishHooks[#finishHooks + 1] = fn
    return #finishHooks
end

function world.transaction.active() return active end

-- Только для стендов: сброс счётчиков и журнала.
function world.transaction._reset()
    backend, journal, seq, active, finishHooks = {}, {}, 0, false, {}
end
