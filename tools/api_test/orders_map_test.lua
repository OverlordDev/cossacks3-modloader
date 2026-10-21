-- orders_map_test — переключатель state machine у api/38_orders.lua (orders.useMapSm, game.execIn("map", ...)).
--
-- Запуск целиком — python tools/run_tests.py (run.lua зовёт run_orders_map). Здесь проверяется только Lua-логика
-- выбора и отката; настоящая игровая state machine карты (Engine::MapStateMachine, game.execIn в C++) в игре НЕ
-- проверялась: вместо неё подставной game.execIn, который записывает вызовы или падает заданной ошибкой.

function run_orders_map()
    local passed, failed = 0, 0
    local function check(title, got, want)
        if got == want then passed = passed + 1 else
            failed = failed + 1
            print(("FAIL orders-map: %s: got %s, want %s"):format(title, tostring(got), tostring(want)))
        end
    end

    local savedExecIn, savedExec = game.execIn, game.exec
    local savedIngame = game.isInGame
    game.isInGame = function() return true end
    local viaGui, viaMap = 0, 0
    game.exec = function() viaGui = viaGui + 1 end
    local mapMode = "ok"
    game.execIn = function(where, code, arg)
        check("execIn: машина карты", where, "map")
        check("execIn: код передан", type(code), "string")
        check("execIn: аргумент передан", type(arg), "string")
        if mapMode == "ok" then viaMap = viaMap + 1 return "" end
        error(mapMode, 0)
    end

    -- По умолчанию выключено: всё идёт старым путём.
    check("по умолчанию флаг выключен", orders.useMapSm, false)
    orders.move(7, 1, 2)
    check("выключено: приказ через game.exec", viaGui, 1)
    check("выключено: game.execIn не звали", viaMap, 0)

    -- Включено и map-машина работает.
    orders.useMapSm = true
    orders.move(7, 1, 2)
    orders.cancel(7)
    orders.cancel(7, true)
    check("включено: приказы через map", viaMap, 3)
    check("включено: game.exec не звали", viaGui, 1)
    check("mapStats: ok", orders.mapStats().ok, 3)

    -- Код не компилируется в map-машине: этот приказ уходит на game.exec, флаг пока включён.
    mapMode = "game script failed in map: state 'ModLoader.Call.9' does not compile"
    local before = viaGui
    orders.move(7, 1, 2)
    check("не компилируется: приказ ушёл на game.exec", viaGui, before + 1)
    check("не компилируется: флаг пока включён", orders.useMapSm, true)
    check("mapStats: fallbacks", orders.mapStats().fallbacks, 1)
    check("mapStats: причина запомнена", (orders.mapStats().lastError or ""):find("does not compile", 1, true) ~= nil, true)

    -- Успех между неудачами сбрасывает счётчик подряд идущих.
    mapMode = "ok"
    orders.move(7, 1, 2)
    mapMode = "game script failed in map: map state machine is not available (no active game?)"
    orders.move(7, 1, 2)
    orders.move(7, 1, 2)
    check("две неудачи после успеха: флаг ещё включён", orders.useMapSm, true)
    orders.move(7, 1, 2)
    check("третья подряд: флаг снят", orders.useMapSm, false)
    before = viaGui
    orders.move(7, 1, 2)
    check("после снятия флага: только game.exec", viaGui, before + 1)

    -- Ошибка выполнения (не компиляции) на запасной путь не уходит: иначе приказ поставится дважды.
    orders.useMapSm = true
    mapMode = "exception while executing script"
    before = viaGui
    local ok, err = pcall(orders.move, 7, 1, 2)
    check("ошибка выполнения: пробрасывается", ok, false)
    check("ошибка выполнения: текст сохранён", tostring(err):find("exception while executing", 1, true) ~= nil, true)
    check("ошибка выполнения: game.exec не звали", viaGui, before)

    -- Старая сборка без game.execIn: флаг игнорируется.
    game.execIn = nil
    orders.useMapSm = true
    before = viaGui
    orders.move(7, 1, 2)
    check("нет game.execIn: приказ через game.exec", viaGui, before + 1)

    orders.useMapSm = false
    game.execIn, game.exec, game.isInGame = savedExecIn, savedExec, savedIngame
    return passed, failed
end
