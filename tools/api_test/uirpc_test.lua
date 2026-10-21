-- uirpc_test — тесты api/83_uirpc.lua (ui.rpc: методы и события между страницей CEF и Lua мода).
--
-- Запуск целиком — python tools/run_tests.py (run.lua зовёт run_uirpc). Отдельно:
--   .\tools\api_test\lua.exe -e "dofile('tools/api_test/fake_game.lua'); dofile('tools/api_test/uirpc_test.lua'); local p,f=run_uirpc('.'); print(p,f); assert(f==0)"
--
-- Страницы здесь нет. Вместо C++-половины (core/WebUi.cpp, LuaHost::RpcDispatch, ui._rpcPush) стоят заглушки:
-- _rpcPush записывает то, что ушло бы странице, а "страница -> Lua" имитируется прямым вызовом ui.rpc._dispatch —
-- ровно тем входом, который зовёт LuaHost::RpcDispatch. Настоящий обмен с браузером в игре не проверялся.

function run_uirpc(root)
    local passed, failed = 0, 0
    local function check(title, got, want)
        if got == want then passed = passed + 1 else
            failed = failed + 1
            print(("FAIL uirpc: %s: got %s, want %s"):format(title, tostring(got), tostring(want)))
        end
    end
    local function raises(title, fn, needle)
        local ok, err = pcall(fn)
        if ok then
            failed = failed + 1
            print("FAIL uirpc: " .. title .. ": expected an error")
        elseif needle and not tostring(err):find(needle, 1, true) then
            failed = failed + 1
            print(("FAIL uirpc: %s: error '%s' lacks '%s'"):format(title, tostring(err), needle))
        else
            passed = passed + 1
        end
    end

    -- Клиентская таблица ui и заглушка _rpcPush; прежнее значение вернём в конце.
    local savedUi = rawget(_G, "ui")
    local pushed, pageOpen = {}, true
    ui = { _rpcPush = function(kind, name, data, id)
        if not pageOpen then return false end
        pushed[#pushed + 1] = { kind = kind, name = name, data = data, id = id }
        return true
    end }
    if root then
        local chunk, err = loadfile(root .. "/api/83_uirpc.lua", "t", _ENV)
        assert(chunk, err)
        chunk()
    end
    local rpc = ui.rpc
    check("модуль создал ui.rpc", type(rpc), "table")

    -- ── метод: страница -> Lua ───────────────────────────────────────────
    rpc.handle("t.add", function(a) return { sum = a.x + a.y } end)
    local ok, res = rpc._dispatch("call", "t.add", { x = 2, y = 3 })
    check("call: ok", ok, true)
    check("call: результат", res.sum, 5)

    ok, res = rpc._dispatch("call", "t.nope", {})
    check("call: нет метода -> отказ", ok, false)
    check("call: текст отказа", tostring(res):find("no such method", 1, true) ~= nil, true)

    rpc.handle("t.boom", function() error("kaboom") end)
    ok, res = rpc._dispatch("call", "t.boom", nil)
    check("call: ошибка метода -> отказ", ok, false)
    check("call: текст ошибки метода", tostring(res):find("kaboom", 1, true) ~= nil, true)

    -- Страница не может попасть ни во что, кроме зарегистрированных методов: пути, функции api и служебные имена.
    for _, bad in ipairs({ "os.exit", "game.exec", "_dispatch", "handlers", "ui.rpc.handle", "t.add.x", "__index", "", "t.add " }) do
        ok = rpc._dispatch("call", bad, {})
        check("call: чужое имя '" .. bad .. "' недоступно", ok, false)
    end
    ok = rpc._dispatch("call", nil, {})
    check("call: имя nil недоступно", ok, false)
    ok = rpc._dispatch("exec", "t.add", {})
    check("неизвестный вид сообщения -> отказ", ok, false)

    rpc.unhandle("t.add")
    ok = rpc._dispatch("call", "t.add", { x = 1, y = 1 })
    check("unhandle: метода больше нет", ok, false)

    -- ── событие: страница -> Lua ─────────────────────────────────────────
    local got1, got2
    local f1 = rpc.on("t.click", function(d) got1 = d.n end)
    rpc.on("t.click", function(d) got2 = d.n * 2 end)
    ok = rpc._dispatch("event", "t.click", { n = 21 })
    check("event: ok", ok, true)
    check("event: первый подписчик", got1, 21)
    check("event: второй подписчик", got2, 42)
    rpc.off("t.click", f1)
    got1 = nil
    rpc._dispatch("event", "t.click", { n = 1 })
    check("off: отписанный не вызывается", got1, nil)
    check("off: остальные работают", got2, 2)
    ok = rpc._dispatch("event", "t.nobody", {})
    check("event: без подписчиков не ошибка", ok, true)
    rpc.on("t.bad", function() error("listener broke") end)
    local after
    rpc.on("t.bad", function() after = true end)
    ok, res = rpc._dispatch("event", "t.bad", {})
    check("event: падающий подписчик -> отказ", ok, false)
    check("event: остальные подписчики всё равно вызваны", after, true)

    -- ── Lua -> страница ──────────────────────────────────────────────────
    check("emit: страница есть", rpc.emit("t.update", { gold = 10 }), true)
    check("emit: вид", pushed[#pushed].kind, "event")
    check("emit: имя", pushed[#pushed].name, "t.update")
    check("emit: данные", pushed[#pushed].data.gold, 10)
    pageOpen = false
    check("emit: страницы нет -> false", rpc.emit("t.update", {}), false)
    pageOpen = true

    -- ── Lua -> страница с ответом ────────────────────────────────────────
    local answer
    local id = rpc.call("t.page", { a = 1 }, function(okFlag, v) answer = { ok = okFlag, v = v } end)
    check("call: id выдан", type(id), "string")
    check("call: вид", pushed[#pushed].kind, "call")
    check("call: id в сообщении", pushed[#pushed].id, id)
    check("call: ждёт ответа", rpc.info().pending, 1)
    ok = rpc._dispatch("reply", "", { id = id, ok = true, v = "pong" })
    check("reply: принят", ok, true)
    check("reply: колбэк получил ответ", answer and answer.v, "pong")
    check("reply: ok", answer and answer.ok, true)
    check("reply: очередь пуста", rpc.info().pending, 0)
    ok = rpc._dispatch("reply", "", { id = id, ok = true, v = "again" })
    check("reply: повторный ответ отвергнут", ok, false)

    id = rpc.call("t.page", nil, function(okFlag, v) answer = { ok = okFlag, v = v } end)
    rpc._dispatch("reply", "", { id = id, ok = false, e = "page said no" })
    check("reply: ошибка страницы", answer.ok, false)
    check("reply: текст ошибки страницы", answer.v, "page said no")

    pageOpen = false
    answer = nil
    check("call: страницы нет -> false", rpc.call("t.page", {}, function(okFlag, v) answer = { ok = okFlag, v = v } end), false)
    check("call: колбэк сразу получил отказ", answer and answer.ok, false)
    check("call: очередь не растёт", rpc.info().pending, 0)
    pageOpen = true

    -- Предел одновременных вызовов
    local refused
    for i = 1, 70 do
        local r = rpc.call("t.many", i, function(okFlag) if not okFlag then refused = true end end)
        if i <= 64 then check("call " .. i .. " принят", type(r), "string") end
    end
    check("сверх предела вызов отвергнут", refused, true)
    check("в очереди не больше предела", rpc.info().pending, 64)

    -- ── имена и bind ─────────────────────────────────────────────────────
    for _, bad in ipairs({ "", "a b", "a;b", "a[1]", "a/b", "ё", string.rep("x", 65) }) do
        raises("имя '" .. bad .. "' отвергнуто", function() rpc.handle(bad, function() end) end, "bad name")
        raises("имя '" .. bad .. "' отвергнуто в emit", function() rpc.emit(bad, {}) end, "bad name")
    end
    raises("не функция", function() rpc.handle("t.x", 5) end, "function")
    raises("имя не строка", function() rpc.on(42, function() end) end, "bad name")

    local mine = rpc.bind("my_mod")
    mine.handle("info", function() return "mine" end)
    ok, res = rpc._dispatch("call", "my_mod.info", nil)
    check("bind: метод с префиксом", res, "mine")
    ok = rpc._dispatch("call", "info", nil)
    check("bind: без префикса не виден", ok, false)
    mine.emit("hello", { a = 1 })
    check("bind: emit с префиксом", pushed[#pushed].name, "my_mod.hello")
    raises("bind: префикс + имя длиннее предела", function() mine.handle(string.rep("y", 60), function() end) end, "bad name")

    local info = rpc.info()
    local names = table.concat(info.methods, ",")
    check("info: методы перечислены", names:find("my_mod.info", 1, true) ~= nil, true)

    ui = savedUi
    return passed, failed
end
