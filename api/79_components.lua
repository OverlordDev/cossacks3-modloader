-- components — Lua-компоненты, привязанные к объектам игры (память движка не трогаем).
--
--   components.register("veteran", {
--       schema   = { kills = "integer", level = "integer", experience = "number" },
--       defaults = { kills = 0, level = 1, experience = 0 },
--       version  = 2,
--       migrate  = { [1] = function(old) old.experience = 0 return old end },   -- v1 -> v2
--       side     = "shared",      -- "shared" | "server" | "client", по умолчанию shared
--       owner    = "my_mod",
--   })
--   components.add(unit, "veteran", { kills = 3 })   --> true | nil, "dead_object"|"exists"
--   local v = components.get(unit, "veteran")        -- ТОЛЬКО ЧТЕНИЕ: v.kills = 1 — ошибка
--   components.set(unit, "veteran", "kills", 4)      -- запись только через API
--   components.update(unit, "veteran", { kills = 5, level = 2 })
--   components.has(unit, "veteran"); components.list(unit) --> { "veteran", ... }
--   components.remove(unit, "veteran")
--   components.query("veteran", { player = 0, fields = { level = 2 }, where = fn, limit = 50 })
--   components.onAdd / onRemove / onChange ("veteran", fn, { owner = "my_mod" }) --> токен
--   components.off(token); components.offOwner("my_mod"); components.unregisterOwner("my_mod")
--   components.save() / components.restore(blob [, resolve]) / components.hash()
--
-- obj — хендл (число) ИЛИ стабильный ID "o12" (objects.id). Компонент ВСЕГДА хранится по ID:
-- если хендл переиспользован другим объектом, чужого компонента он не получит (см. 78_objid.lua).
--
-- СТОРОНЫ.
--   shared  — меняется на server/shared (нужен game.exec), входит в components.hash() и сейв.
--   server  — как shared, но в hash НЕ входит (состояние только хоста, у других машин его нет).
--   client  — любая сторона может менять, в hash и сейв НЕ входит (интерфейс, эффекты).
-- Клиент компоненты shared/server только читает (HANDOFF, инвариант 7).
--
-- ЛИМИТЫ. Не больше LIMIT_BYTES (4096) на компонент в каноническом виде, таблицы
-- в полях — не глубже LIMIT_DEPTH (4) и не больше LIMIT_ENTRIES (256) записей; значения в
-- таблицах — число/строка/булево/вложенная таблица. Лишнее поле, чужой тип, NaN — ошибка.
--
-- КОЛБЭКИ получают (id, handle, data, info), где data — ОБЫЧНАЯ копия значений (не ссылка).
-- Ошибка в колбэке пишется в лог и не ломает остальных; цепочка колбэков глубже
-- LIMIT_REENTRY (8) обрывается. Объект уничтожен (unit.destroy) -> компоненты снимаются
-- с причиной "destroyed"; game.end/game.menu -> всё очищается без колбэков.
--
-- Не проверено в игре: сборка идёт на подставных данных (tools/api_test/core_api_test.lua).

components = {}

local LIMIT_BYTES, LIMIT_DEPTH, LIMIT_ENTRIES, LIMIT_REENTRY = 4096, 4, 256, 8

local defs = {}        -- [name] = def
local store = {}       -- [id] = { [name] = rec }
local byName = {}      -- [name] = { [id] = true }
local cbs = { add = {}, remove = {}, change = {} }   -- [kind] = { [token] = { name, fn, owner } }
local tokenSeq = 0
local depth = 0
local linked = false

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

local function fail(msg) error("components." .. msg, 3) end

-- ---------- значения ----------

local function deepCopy(v, level)
    if type(v) ~= "table" then return v end
    local out = {}
    for k, x in pairs(v) do out[k] = deepCopy(x, (level or 0) + 1) end
    return out
end

local function sortedKeys(t)
    local keys = {}
    for k in pairs(t) do keys[#keys + 1] = k end
    table.sort(keys, function(a, b)
        local ta, tb = type(a), type(b)
        if ta ~= tb then return ta == "number" end   -- числа раньше строк
        return a < b
    end)
    return keys
end

-- Каноническая запись значения: одинакова на всех машинах (порядок ключей отсортирован).
local function canon(v)
    local t = type(v)
    if t == "number" then
        if math.type(v) == "integer" then return string.format("%d", v) end
        return string.format("%.14g", v)
    elseif t == "boolean" then return v and "T" or "F"
    elseif t == "string" then return string.format("%q", v)
    elseif t == "table" then
        local parts = {}
        for _, k in ipairs(sortedKeys(v)) do
            parts[#parts + 1] = canon(k) .. "=" .. canon(v[k])
        end
        return "{" .. table.concat(parts, ",") .. "}"
    end
    return "nil"
end

-- Проверка вложенной таблицы: глубина, число записей, типы. Возвращает nil или текст ошибки.
local function checkTable(t, level, budget, path)
    if level > LIMIT_DEPTH then return path .. ": table deeper than " .. LIMIT_DEPTH end
    for k, v in pairs(t) do
        budget.n = budget.n + 1
        if budget.n > LIMIT_ENTRIES then return path .. ": more than " .. LIMIT_ENTRIES .. " entries" end
        local tk = type(k)
        if tk ~= "string" and math.type(k) ~= "integer" then return path .. ": key must be string or integer" end
        local tv = type(v)
        if tv == "table" then
            local e = checkTable(v, level + 1, budget, path .. "." .. tostring(k))
            if e then return e end
        elseif tv == "number" then
            if v ~= v or v == math.huge or v == -math.huge then return path .. "." .. tostring(k) .. ": NaN/inf" end
        elseif tv ~= "string" and tv ~= "boolean" then
            return path .. "." .. tostring(k) .. ": " .. tv .. " is not allowed"
        end
    end
    return nil
end

local function typeSpec(raw)
    if type(raw) == "string" then
        local optional = raw:sub(-1) == "?"
        return { type = optional and raw:sub(1, -2) or raw, optional = optional }
    end
    if type(raw) == "table" then
        return { type = raw.type, optional = raw.optional == true or (type(raw.type) == "string" and raw.type:sub(-1) == "?"),
                 min = raw.min, max = raw.max, enum = raw.enum }
    end
    return nil
end

local KNOWN = { integer = true, number = true, string = true, boolean = true, table = true }

-- Проверка одного поля по схеме. Возвращает nil или текст ошибки.
local function checkField(name, field, spec, v)
    if v == nil then
        if spec.optional then return nil end
        return name .. "." .. field .. " is required"
    end
    local t = spec.type
    if t == "integer" then
        if math.type(v) ~= "integer" then
            if type(v) == "number" and v == math.floor(v) and v ~= math.huge and v ~= -math.huge then return nil end
            return name .. "." .. field .. " must be an integer, got " .. type(v) .. (type(v) == "number" and (" " .. v) or "")
        end
    elseif t == "number" then
        if type(v) ~= "number" or v ~= v or v == math.huge or v == -math.huge then
            return name .. "." .. field .. " must be a finite number"
        end
    elseif t == "string" then
        if type(v) ~= "string" then return name .. "." .. field .. " must be a string, got " .. type(v) end
    elseif t == "boolean" then
        if type(v) ~= "boolean" then return name .. "." .. field .. " must be a boolean, got " .. type(v) end
    elseif t == "table" then
        if type(v) ~= "table" then return name .. "." .. field .. " must be a table, got " .. type(v) end
        local e = checkTable(v, 1, { n = 0 }, name .. "." .. field)
        if e then return e end
    end
    if type(v) == "number" then
        if spec.min and v < spec.min then return name .. "." .. field .. " < min " .. spec.min end
        if spec.max and v > spec.max then return name .. "." .. field .. " > max " .. spec.max end
    end
    if spec.enum then
        local okEnum = false
        for _, e in ipairs(spec.enum) do if e == v then okEnum = true end end
        if not okEnum then return name .. "." .. field .. " not in enum" end
    end
    return nil
end

-- Полная проверка данных компонента. Возвращает nil или текст ошибки.
local function validate(def, data)
    for field in pairs(data) do
        if not def.fields[field] then return def.name .. ": unknown field '" .. tostring(field) .. "'" end
    end
    for _, field in ipairs(def.order) do
        local e = checkField(def.name, field, def.fields[field], data[field])
        if e then return e end
    end
    if #canon(data) > LIMIT_BYTES then return def.name .. ": component bigger than " .. LIMIT_BYTES .. " bytes" end
    return nil
end

-- Целые, пришедшие как float (3.0), храним целыми: иначе canon() даст "3" и "3.0" на разных машинах.
local function normalize(def, data)
    for field, spec in pairs(def.fields) do
        local v = data[field]
        if spec.type == "integer" and type(v) == "number" then data[field] = math.tointeger(v) or v end
    end
end

-- ---------- доступ ----------

-- Что на самом деле лежит под obj: id, handle. Для строки "o12" — ID, для числа — хендл.
local function resolve(obj, create)
    if type(obj) == "string" then
        local h = objects.byId(obj)
        if not h then return nil end
        return obj, h
    end
    local h = math.tointeger(tonumber(obj))
    if not h then return nil end
    local id = objects.id(h)
    if not id then return nil end
    return id, h
end

local function needWrite(def, where)
    if def.side == "client" then return end
    if not game.exec then
        fail(where .. ": component '" .. def.name .. "' is " .. def.side ..
             "; client scripts only read it (change it from server/shared code)")
    end
end

local function getDef(name, where)
    local def = defs[name]
    if not def then fail(where .. ": unknown component '" .. tostring(name) .. "' (components.register first)") end
    return def
end

local function ensureLink()
    if linked then return end
    linked = true
    objects._ensureEvents()
    objects._onForget(function(id, handle)
        local rec = store[id]
        if not rec then return end
        for _, name in ipairs(sortedKeys(rec)) do
            components._drop(id, name, "destroyed", handle)
        end
    end)
    objects._onReset(function()
        store, byName = {}, {}
    end)
end

local function fire(kind, name, id, handle, data, info)
    local list = cbs[kind]
    local keys = {}
    for t, c in pairs(list) do if c.name == name then keys[#keys + 1] = t end end
    if #keys == 0 then return end
    table.sort(keys)
    if depth >= LIMIT_REENTRY then
        say("warn", "components: callback chain deeper than " .. LIMIT_REENTRY .. " on '" .. name .. "', cut")
        return
    end
    depth = depth + 1
    for _, t in ipairs(keys) do
        local c = list[t]
        if c then
            local ok, err = pcall(c.fn, id, handle, deepCopy(data), info)
            if not ok then say("warn", "components: " .. kind .. " callback of '" .. name .. "' failed: " .. tostring(err)) end
        end
    end
    depth = depth - 1
end

-- Снять компонент без проверок прав (внутреннее). reason: removed | destroyed | unregister.
function components._drop(id, name, reason, handle)
    local rec = store[id] and store[id][name]
    if not rec then return false end
    store[id][name] = nil
    if not next(store[id]) then store[id] = nil end
    if byName[name] then
        byName[name][id] = nil
        if not next(byName[name]) then byName[name] = nil end
    end
    fire("remove", name, id, handle or objects.byId(id), rec.data, { reason = reason })
    return true
end

-- ---------- регистрация ----------

function components.register(name, spec)
    if type(name) ~= "string" or not name:match("^[%a_][%w_%.]*$") then
        fail("register: name must be an identifier like 'veteran' or 'my_mod.veteran'")
    end
    if type(spec) ~= "table" or type(spec.schema) ~= "table" then fail("register: spec.schema table is required") end
    local side = spec.side or "shared"
    if side ~= "shared" and side ~= "server" and side ~= "client" then
        fail("register: side must be shared, server or client")
    end
    local version = spec.version == nil and 1 or math.tointeger(spec.version)
    if not version or version < 1 then fail("register: version must be an integer >= 1") end
    local old = defs[name]
    local owner = spec.owner and tostring(spec.owner) or nil
    if old and old.owner ~= owner then
        fail("register: '" .. name .. "' is already registered by " .. tostring(old.owner or "someone else"))
    end
    local fields, order = {}, {}
    for field, raw in pairs(spec.schema) do
        local s = typeSpec(raw)
        if type(field) ~= "string" or not s or not KNOWN[s.type] then
            fail("register: bad schema for '" .. tostring(field) .. "' (integer, number, string, boolean, table; '?' = optional)")
        end
        fields[field] = s
        order[#order + 1] = field
    end
    table.sort(order)
    local def = { name = name, fields = fields, order = order, side = side, version = version,
                  owner = owner, migrate = spec.migrate or {}, defaults = {} }
    if type(spec.defaults) == "table" then
        for k, v in pairs(spec.defaults) do def.defaults[k] = deepCopy(v) end
    end
    local e = validate(def, (function()    -- defaults сами должны пройти схему, кроме обязательных без значения
        local probe = deepCopy(def.defaults)
        for _, f in ipairs(order) do
            if probe[f] == nil and not fields[f].optional then probe[f] = ({ integer = 0, number = 0, string = "", boolean = false, table = {} })[fields[f].type] end
        end
        return probe
    end)())
    if e then fail("register: bad defaults: " .. e) end
    defs[name] = def
    return true
end

function components.registered(name)
    local d = defs[name]
    return d and { name = d.name, version = d.version, side = d.side, owner = d.owner } or nil
end

-- ---------- add / get / set / remove ----------

local function build(def, data)
    local out = deepCopy(def.defaults)
    for k, v in pairs(data or {}) do out[k] = deepCopy(v) end
    normalize(def, out)
    return out
end

function components.add(obj, name, data, opts)
    local def = getDef(name, "add")
    needWrite(def, "add")
    ensureLink()
    if data ~= nil and type(data) ~= "table" then fail("add: data must be a table or nil") end
    local id, h = resolve(obj)
    if not id then return nil, "dead_object" end
    local replace = type(opts) == "table" and opts.replace == true
    if store[id] and store[id][name] and not replace then return nil, "exists" end
    local merged = build(def, data)
    local e = validate(def, merged)
    if e then fail("add: " .. e) end
    store[id] = store[id] or {}
    local had = store[id][name]
    store[id][name] = { data = merged, version = def.version, added = gtime(),
                        owner = type(opts) == "table" and opts.owner or def.owner }
    byName[name] = byName[name] or {}
    byName[name][id] = true
    if had then
        fire("change", name, id, h, merged, { changes = { _replaced = true } })
    else
        fire("add", name, id, h, merged, {})
    end
    return true
end

local function readonlyProxy(rec)
    return setmetatable({}, {
        __index = function(_, k)
            local v = rec.data[k]
            if type(v) == "table" then return deepCopy(v) end
            return v
        end,
        __newindex = function(_, k)
            error("components: component data is read-only (tried to set '" .. tostring(k) ..
                  "'); use components.set/update", 2)
        end,
        __pairs = function()
            local keys, i = sortedKeys(rec.data), 0
            return function()
                i = i + 1
                local k = keys[i]
                if k ~= nil then
                    local v = rec.data[k]
                    return k, type(v) == "table" and deepCopy(v) or v
                end
            end
        end,
        __len = function() return 0 end,
        __metatable = "components: locked",
    })
end

function components.get(obj, name)
    local id = resolve(obj)
    local rec = id and store[id] and store[id][name]
    if not rec then return nil end
    return readonlyProxy(rec)
end

-- Обычная копия (можно менять, на компонент не влияет).
function components.copy(obj, name)
    local id = resolve(obj)
    local rec = id and store[id] and store[id][name]
    return rec and deepCopy(rec.data) or nil
end

function components.has(obj, name)
    local id = resolve(obj)
    return id ~= nil and store[id] ~= nil and store[id][name] ~= nil
end

function components.list(obj)
    local id = resolve(obj)
    local out = {}
    if id and store[id] then out = sortedKeys(store[id]) end
    return out
end

-- Служебное: когда добавлен, версия, владелец. nil, если компонента нет.
function components.info(obj, name)
    local id = resolve(obj)
    local rec = id and store[id] and store[id][name]
    if not rec then return nil end
    return { version = rec.version, added = rec.added, owner = rec.owner, side = defs[name] and defs[name].side }
end

function components.update(obj, name, patch)
    local def = getDef(name, "update")
    needWrite(def, "update")
    if type(patch) ~= "table" then fail("update: patch must be a table") end
    local id, h = resolve(obj)
    local rec = id and store[id] and store[id][name]
    if not rec then return nil, id and "no_component" or "dead_object" end
    local merged = deepCopy(rec.data)
    local changes = {}
    for k, v in pairs(patch) do
        if not def.fields[k] then fail("update: " .. name .. ": unknown field '" .. tostring(k) .. "'") end
        merged[k] = deepCopy(v)
    end
    normalize(def, merged)
    local e = validate(def, merged)
    if e then fail("update: " .. e) end
    for _, k in ipairs(sortedKeys(patch)) do
        if canon(rec.data[k]) ~= canon(merged[k]) then changes[k] = { old = deepCopy(rec.data[k]), new = deepCopy(merged[k]) } end
    end
    if not next(changes) then return true end
    rec.data = merged
    fire("change", name, id, h, merged, { changes = changes })
    return true
end

function components.set(obj, name, field, value)
    return components.update(obj, name, { [field] = value })
end

function components.remove(obj, name)
    local def = getDef(name, "remove")
    needWrite(def, "remove")
    local id = resolve(obj)
    if not id then return nil, "dead_object" end
    return components._drop(id, name, "removed")
end

-- Все объекты с компонентом (в порядке появления ID). filter = { player=, fields={}, where=fn(data,id,handle), limit= }.
function components.query(name, filter)
    getDef(name, "query")
    filter = filter or {}
    local ids = byName[name] and sortedKeys(byName[name]) or {}
    table.sort(ids, function(a, b) return (objects.idNumber(a) or 0) < (objects.idNumber(b) or 0) end)
    local out = {}
    for _, id in ipairs(ids) do
        local rec = store[id] and store[id][name]
        local h = rec and objects.byId(id)
        if rec and h then
            local pass = true
            if filter.player ~= nil then
                local ok, pl = pcall(objects.get, h, "pl")
                pass = ok and pl == filter.player
            end
            if pass and filter.fields then
                for k, want in pairs(filter.fields) do
                    if canon(rec.data[k]) ~= canon(want) then pass = false break end
                end
            end
            if pass and filter.where then
                local ok, r = pcall(filter.where, readonlyProxy(rec), id, h)
                pass = ok and r == true
            end
            if pass then
                out[#out + 1] = { id = id, handle = h, data = deepCopy(rec.data) }
                if filter.limit and #out >= filter.limit then break end
            end
        end
    end
    return out
end

function components.count(name)
    local n = 0
    for _ in pairs(byName[name] or {}) do n = n + 1 end
    return n
end

-- ---------- колбэки ----------

local function subscribe(kind, name, fn, opts)
    if type(name) ~= "string" then fail("on" .. kind .. ": component name must be a string") end
    if type(fn) ~= "function" then fail("on" .. kind .. ": callback must be a function") end
    tokenSeq = tokenSeq + 1
    cbs[kind][tokenSeq] = { name = name, fn = fn, owner = type(opts) == "table" and opts.owner or nil }
    return kind .. ":" .. tokenSeq
end

function components.onAdd(name, fn, opts) return subscribe("add", name, fn, opts) end
function components.onRemove(name, fn, opts) return subscribe("remove", name, fn, opts) end
function components.onChange(name, fn, opts) return subscribe("change", name, fn, opts) end

function components.off(token)
    local kind, n = tostring(token):match("^(%a+):(%d+)$")
    if not kind or not cbs[kind] then return false end
    local had = cbs[kind][tonumber(n)] ~= nil
    cbs[kind][tonumber(n)] = nil
    return had
end

function components.offOwner(owner)
    local n = 0
    for _, list in pairs(cbs) do
        for t, c in pairs(list) do
            if c.owner == owner then list[t] = nil n = n + 1 end
        end
    end
    return n
end

-- Выгрузка мода: снять его колбэки, его схемы и все данные этих схем. Возвращает число снятых компонентов.
function components.unregisterOwner(owner)
    components.offOwner(owner)
    local removed = 0
    for name, def in pairs(defs) do
        if def.owner == owner then
            for _, id in ipairs(sortedKeys(byName[name] or {})) do
                if components._drop(id, name, "unregister") then removed = removed + 1 end
            end
            defs[name] = nil
        end
    end
    return removed
end

-- ---------- сейв, hash ----------

local function persistKey(h)
    local ok, v = pcall(objects.get, h, "id")   -- TObj.id: постоянный ли он между сейвами — в игре не проверено
    if ok and v ~= nil then return tostring(v) end
    return nil
end

-- Что писать в сейв: { v = 1, items = { { key=, comps = { name = { v=, data= } } } } }.
-- Компоненты side="client" не пишутся. keyFn(handle) -> постоянный ключ объекта (иначе TObj.id).
function components.save(keyFn)
    keyFn = keyFn or persistKey
    local items, skipped = {}, 0
    local ids = sortedKeys(store)
    table.sort(ids, function(a, b) return (objects.idNumber(a) or 0) < (objects.idNumber(b) or 0) end)
    for _, id in ipairs(ids) do
        local h = objects.byId(id)
        local key = h and keyFn(h)
        local comps, any = {}, false
        for _, name in ipairs(sortedKeys(store[id])) do
            local def = defs[name]
            if def and def.side ~= "client" then
                comps[name] = { v = store[id][name].version, data = deepCopy(store[id][name].data) }
                any = true
            end
        end
        if any then
            if key then items[#items + 1] = { key = key, comps = comps } else skipped = skipped + 1 end
        end
    end
    return { v = 1, items = items, skipped = skipped }
end

-- Вернуть из сейва. resolve(key) -> handle (иначе: перебор objects.list по TObj.id). Версия компонента старше —
-- идут миграции def.migrate[v](data) -> data по цепочке; новее или схема не прошла — запись отбрасывается.
-- Возвращает отчёт { restored, migrated, dropped, missing }.
function components.restore(blob, resolveFn)
    local report = { restored = 0, migrated = 0, dropped = 0, missing = 0 }
    if type(blob) ~= "table" or blob.v ~= 1 or type(blob.items) ~= "table" then return report, "bad_blob" end
    ensureLink()
    if not resolveFn then
        local index = {}
        for _, h in ipairs(objects.list()) do
            local k = persistKey(h)
            if k then index[k] = h end
        end
        resolveFn = function(key) return index[key] end
    end
    for _, item in ipairs(blob.items) do
        local h = resolveFn(item.key)
        local id = h and objects.id(h)
        if not id then
            report.missing = report.missing + 1
        else
            for _, name in ipairs(sortedKeys(item.comps or {})) do
                local saved, def = item.comps[name], defs[name]
                if not def or type(saved) ~= "table" or type(saved.data) ~= "table" then
                    report.dropped = report.dropped + 1
                else
                    local data, v, good = deepCopy(saved.data), math.tointeger(saved.v) or 0, true
                    if v > def.version then good = false end
                    local migrated = false
                    while good and v < def.version do
                        local step = def.migrate[v]
                        if type(step) ~= "function" then good = false break end
                        local ok, res = pcall(step, data)
                        if not ok or type(res) ~= "table" then good = false break end
                        data, v, migrated = res, v + 1, true
                    end
                    if good then
                        data = build(def, data)
                        good = validate(def, data) == nil
                    end
                    if good then
                        store[id] = store[id] or {}
                        store[id][name] = { data = data, version = def.version, added = gtime(), owner = def.owner }
                        byName[name] = byName[name] or {}
                        byName[name][id] = true
                        report.restored = report.restored + 1
                        if migrated then report.migrated = report.migrated + 1 end
                        fire("add", name, id, h, data, { restored = true })
                    else
                        report.dropped = report.dropped + 1
                    end
                end
            end
        end
    end
    return report
end

-- FNV-1a по каноническому виду shared-компонентов (для Desync Watchdog). 8 hex-знаков.
function components.hash()
    local ids = sortedKeys(store)
    table.sort(ids, function(a, b) return (objects.idNumber(a) or 0) < (objects.idNumber(b) or 0) end)
    local parts = {}
    for _, id in ipairs(ids) do
        for _, name in ipairs(sortedKeys(store[id])) do
            local def = defs[name]
            if def and def.side == "shared" then
                parts[#parts + 1] = id .. ":" .. name .. "@" .. store[id][name].version .. canon(store[id][name].data)
            end
        end
    end
    local s = table.concat(parts, "\n")
    local hsh = 2166136261
    for i = 1, #s do
        hsh = ((hsh ~ s:byte(i)) * 16777619) & 0xFFFFFFFF
    end
    return string.format("%08x", hsh)
end

-- Полный сброс (game.end делает сам через objects.reset). Данные + колбэки + схемы остаются.
function components.clear()
    store, byName = {}, {}
end
