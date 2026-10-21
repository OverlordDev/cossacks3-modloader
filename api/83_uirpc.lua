-- ui.rpc — обмен между страницей CEF и Lua мода: именованные методы и события. Только client.
--
-- ЗАЧЕМ. Раньше страница могла выполнить в Lua любой код (game.lua) или позвать любую функцию api (game.api) —
-- через это текст на странице превращался в код с правами консоли, а правка мира со страницы обходила lockstep.
-- Теперь страница зовёт только то, что мод явно зарегистрировал; произвольный код не исполняется нигде:
-- по проводу ходят имя и JSON-данные, ничего больше.
--
--   -- client.lua мода
--   ui.rpc.handle("my_mod.getInfo", function(args) return { hp = 5, id = args.id } end)  -- метод: страница ждёт ответ
--   ui.rpc.on("my_mod.clicked", function(data) net.send("my_mod.buy", data) end)        -- событие от страницы
--   ui.rpc.emit("my_mod.update", { gold = 10 })                                         -- событие странице
--   ui.rpc.call("my_mod.pageMethod", { x = 1 }, function(ok, result) end)               -- метод страницы
--   local rpc = ui.rpc.bind("my_mod")     -- те же handle/on/emit/call, к именам добавляется префикс "my_mod."
--
--   // страница
--   const info = await game.rpc("my_mod.getInfo", { id: 5 });    // ответ метода, ошибка метода = исключение
--   game.emit("my_mod.clicked", { x: 1 });                       // без ответа
--   game.on("my_mod.update", (data) => { ... });                 // события из Lua
--   game.expose("my_mod.pageMethod", async (args) => result);    // метод, который зовёт Lua
--
-- Имена: буквы, цифры и _ . : - до 64 знаков; чужой префикс не защищён, поэтому называйте "<id мода>.<метод>".
-- Данные — любые JSON-совместимые значения (таблица с ключами 1..n — массив, иначе объект); функции становятся null.
-- Размер сообщения — до 256 КБ. Метод выполняется синхронно в главном потоке игры: тяжёлую работу в нём не делайте.
-- Всё, что меняет мир, по-прежнему должно идти через net.send на сервер: метод страницы — не обход lockstep.
--
-- События Lua -> страница, посланные до загрузки страницы или до game.on, теряются. Страница сообщает о
-- готовности сама: game.emit("my_mod.ready"), Lua отвечает ui.rpc.emit("my_mod.state", ...).
--
-- Сторона client: на server таблицы ui нет, модуль тогда ничего не делает.

if type(ui) ~= "table" then return end

local rpc = {}
ui.rpc = rpc

local MAX_PENDING = 64     -- одновременно ожидающих ответа вызовов Lua -> страница
local CALL_TIMEOUT = 10    -- секунд до "timeout" (проверяется при следующем вызове и приходе сообщений)

local handlers = {}        -- [имя] = функция (читается только rawget: никаких обходов по путям)
local listeners = {}       -- [имя] = { функции }
local pending = {}         -- [id] = { cb, name, t }
local pendingCount, nextId = 0, 0

local function checkName(name, level)
    if type(name) ~= "string" or #name == 0 or #name > 64 or name:find("[^%w_%.:%-]") then
        error("ui.rpc: bad name " .. tostring(name) .. " (letters, digits and _ . : - , up to 64 characters)", level or 3)
    end
end

local function checkFn(fn, what)
    if type(fn) ~= "function" then error("ui.rpc." .. what .. ": a function is required", 3) end
end

-- Просроченные вызовы Lua -> страница завершаются отказом "timeout".
local function sweep()
    local now = os.clock()
    for id, p in pairs(pending) do
        if now - p.t > CALL_TIMEOUT then
            pending[id] = nil
            pendingCount = pendingCount - 1
            if p.cb then pcall(p.cb, false, "timeout") end
        end
    end
end

-- ── Lua: принять ─────────────────────────────────────────────────────────

-- Метод: страница зовёт game.rpc(name, args) и получает то, что вернёт функция (или ошибку).
function rpc.handle(name, fn)
    checkName(name)
    checkFn(fn, "handle")
    handlers[name] = fn
end

function rpc.unhandle(name)
    checkName(name)
    handlers[name] = nil
end

-- Событие от страницы (game.emit): без ответа, подписчиков может быть много.
function rpc.on(name, fn)
    checkName(name)
    checkFn(fn, "on")
    local list = listeners[name]
    if not list then list = {}; listeners[name] = list end
    list[#list + 1] = fn
    return fn
end

function rpc.off(name, fn)
    checkName(name)
    local list = listeners[name]
    if not list then return false end
    for i = #list, 1, -1 do
        if fn == nil or list[i] == fn then
            table.remove(list, i)
            if fn ~= nil then break end
        end
    end
    if #list == 0 then listeners[name] = nil end
    return true
end

-- ── Lua: отправить ───────────────────────────────────────────────────────

-- Событие странице: game.on(name, fn). false — страницы нет на экране.
function rpc.emit(name, data)
    checkName(name)
    return ui._rpcPush("event", name, data) and true or false
end

-- Метод страницы (game.expose): cb(ok, результат или текст ошибки). Возвращает id вызова или false.
function rpc.call(name, args, cb)
    checkName(name)
    if cb ~= nil then checkFn(cb, "call") end
    sweep()
    if pendingCount >= MAX_PENDING then
        if cb then cb(false, "too many pending calls") end
        return false
    end
    nextId = nextId + 1
    local id = tostring(nextId)
    pending[id] = { cb = cb, name = name, t = os.clock() }
    pendingCount = pendingCount + 1
    if not ui._rpcPush("call", name, args, id) then
        pending[id] = nil
        pendingCount = pendingCount - 1
        if cb then cb(false, "no page is open") end
        return false
    end
    return id
end

-- ── служебное ────────────────────────────────────────────────────────────

-- Те же четыре функции с префиксом мода: local rpc = ui.rpc.bind("my_mod"); rpc.handle("getInfo", f).
function rpc.bind(prefix)
    checkName(prefix)
    local p = prefix .. "."
    return {
        handle   = function(name, fn) checkName(p .. tostring(name)); return rpc.handle(p .. name, fn) end,
        unhandle = function(name) return rpc.unhandle(p .. name) end,
        on       = function(name, fn) checkName(p .. tostring(name)); return rpc.on(p .. name, fn) end,
        off      = function(name, fn) return rpc.off(p .. name, fn) end,
        emit     = function(name, data) checkName(p .. tostring(name)); return rpc.emit(p .. name, data) end,
        call     = function(name, args, cb) checkName(p .. tostring(name)); return rpc.call(p .. name, args, cb) end,
    }
end

-- Что зарегистрировано (для отладки): { methods = {...}, events = {...}, pending = n }.
function rpc.info()
    local methods, events = {}, {}
    for name in pairs(handlers) do methods[#methods + 1] = name end
    for name in pairs(listeners) do events[#events + 1] = name end
    table.sort(methods)
    table.sort(events)
    return { methods = methods, events = events, pending = pendingCount }
end

-- Вход для модлоадера (core/WebUi.cpp -> LuaHost::RpcDispatch): страница прислала сообщение.
-- kind: "call" — метод, "event" — событие, "reply" — ответ страницы на rpc.call (arg = { id, ok, v | e }).
-- Возвращает (true, значение) или (false, текст ошибки). Имя не ищется по путям: только rawget таблиц выше.
function rpc._dispatch(kind, name, arg)
    sweep()
    if kind == "call" then
        local fn = rawget(handlers, name)
        if not fn then return false, "no such method: " .. tostring(name) end
        local ok, result = pcall(fn, arg)
        if not ok then return false, tostring(result) end
        return true, result
    elseif kind == "event" then
        local list = rawget(listeners, name)
        local failed
        if list then
            -- копия списка: обработчик может отписаться или подписаться во время обхода
            local copy = {}
            for i = 1, #list do copy[i] = list[i] end
            for i = 1, #copy do
                local ok, err = pcall(copy[i], arg)
                if not ok and not failed then failed = tostring(err) end
            end
        end
        if failed then return false, "event handler failed: " .. failed end
        return true, nil
    elseif kind == "reply" then
        local id = type(arg) == "table" and tostring(arg.id) or nil
        local p = id and pending[id]
        if not p then return false, "no such pending call (timed out?)" end
        pending[id] = nil
        pendingCount = pendingCount - 1
        if p.cb then
            if arg.ok then pcall(p.cb, true, arg.v) else pcall(p.cb, false, arg.e ~= nil and tostring(arg.e) or "page method failed") end
        end
        return true, nil
    end
    return false, "bad rpc kind"
end
