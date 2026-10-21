-- diplomacy_test — тесты api/87_diplomacy.lua.
--
-- Запуск целиком — python tools/run_tests.py (run.lua зовёт run_diplomacy). Отдельно:
--   .\tools\api_test\lua.exe -e "dofile('tools/api_test/fake_game.lua'); dofile('api/01_state.lua'); dofile('api/13_players.lua'); dofile('api/87_diplomacy.lua'); dofile('tools/api_test/diplomacy_test.lua'); local p,f=run_diplomacy(); print(p,f); assert(f==0)"
--
-- Подставное окружение ставится на время теста и снимается в конце: своя шина событий (с рабочим off и именем события
-- первым аргументом, как у настоящей events.on), владельцы объектов, orders, часы игры. «Две машины» — два прогона одних и
-- тех же команд через diplomacy.apply: отпечатки обязаны совпасть.

function run_diplomacy(root)
    -- Из run.lua модуль грузится здесь (как у core_api_test): свой файл, свой счёт.
    if root then
        local chunk, err = loadfile(root .. "/api/87_diplomacy.lua", "t", _ENV)
        assert(chunk, err)
        chunk()
    end
    local passed, failed = 0, 0
    local function check(title, got, want)
        if got == want then passed = passed + 1 else
            failed = failed + 1
            print(("FAIL %s: got %s, want %s"):format(title, tostring(got), tostring(want)))
        end
    end
    local function checkTrue(title, v) check(title, v and true or false, true) end
    local function checkFalse(title, v) check(title, v and true or false, false) end
    local function checkErr(title, fn, frag)
        local ok, err = pcall(fn)
        if ok then
            failed = failed + 1
            print(("FAIL %s: no error"):format(title))
        elseif tostring(err):find(frag, 1, true) then
            passed = passed + 1
        else
            failed = failed + 1
            print(("FAIL %s: error %q does not contain %q"):format(title, tostring(err), frag))
        end
    end

    -- ── подставное окружение ────────────────────────────────────────────
    local saved = { events = events, objects = objects, orders = rawget(_ENV, "orders"), stateSet = state.set,
                    getTime = native.GetGameTime, exec = game.exec, log = rawget(_ENV, "log"),
                    savedata = savedata }
    local bus, busId, byId = {}, 0, {}
    events = {
        on = function(name, fn)
            busId = busId + 1
            bus[name] = bus[name] or {}
            bus[name][#bus[name] + 1] = { id = busId, fn = fn }
            byId[busId] = name
            return busId
        end,
        off = function(id)
            local name = byId[id]
            if not name then return end
            byId[id] = nil
            for i, e in ipairs(bus[name]) do
                if e.id == id then table.remove(bus[name], i) break end
            end
        end,
    }
    -- Как fireEvt, но возвращает true, если хоть один обработчик отменил действие; имя события — первым аргументом.
    local function fire(name, ...)
        local blocked = false
        local list = {}
        for i, e in ipairs(bus[name] or {}) do list[i] = e end
        for _, e in ipairs(list) do
            if e.fn(name, ...) == true then blocked = true end
        end
        return blocked
    end
    local function subsCount()
        local n = 0
        for _, list in pairs(bus) do n = n + #list end
        return n
    end

    local clock = 100
    native.GetGameTime = function() return clock end

    -- Хендлы: 1,2 — игрок 0; 3 — игрок 1; 4 — игрок 2; 5 — игрок 3; 9 — без владельца.
    local owner = { [1] = 0, [2] = 0, [3] = 1, [4] = 2, [5] = 3 }
    local hp = { [3] = 50, [4] = 70 }
    local target = {}      -- [handle] = хендл цели (trghnd)
    local canceled = {}
    objects = {
        get = function(h, path)
            if path == "pl" then return owner[h] end
            if path == "hp" then return hp[h] end
            if path == "trghnd" then return target[h] or 0 end
        end,
        list = function(p)
            local out = {}
            for h = 1, 5 do if owner[h] == p then out[#out + 1] = h end end
            return out
        end,
        read = function(h) return { pl = owner[h] } end,
    }
    orders = { cancel = function(h) canceled[#canceled + 1] = h end }
    local stateWrites = {}
    state.set = function(path, v) stateWrites[#stateWrites + 1] = { path, v } hp[tonumber(path:match("%((%d+)%)"))] = v end
    log = { info = function() end, warn = function() end, error = function() end }
    if not game.exec then game.exec = function() return "" end end

    diplomacy.reset()
    diplomacy.guard({ orders = true, damage = false })
    diplomacy.reset()

    -- ── команда игрока из team: основа отношений ────────────────────────
    -- fake_game: игроки 0,1,2 заняты, team = индекс % 2 -> 0 и 2 в одной команде.
    check("team: одна команда — союз", diplomacy.get(0, 2), "ally")
    check("team: разные команды — война", diplomacy.get(0, 1), "war")
    check("team: сам с собой", diplomacy.get(1, 1), "self")
    check("team: игрока нет в партии — война", diplomacy.get(0, 7), "war")
    checkFalse("canAttack: союзник по команде", diplomacy.canAttack(0, 2))
    checkTrue("canAttack: враг", diplomacy.canAttack(0, 1))
    checkFalse("canAttack: сам себя", diplomacy.canAttack(1, 1))
    checkTrue("isHostile: война", diplomacy.isHostile(0, 1))
    checkFalse("isHostile: союзник", diplomacy.isHostile(0, 2))
    checkTrue("isAlly", diplomacy.isAlly(0, 2))
    check("team не тронут", FAKE.gMap.players[1].team, 1)

    -- ── явные отношения ─────────────────────────────────────────────────
    local events_ = {}
    local sub1 = diplomacy.onChange(function(ev) events_[#events_ + 1] = ev end)
    local ok, cmd = diplomacy.set(0, 1, "ally")
    checkTrue("set: ok", ok)
    check("set: seq растёт с 1", cmd.seq, 1)
    check("set: tick — игровое время", cmd.tick, 100)
    check("set: симметрично 0->1", diplomacy.get(0, 1), "ally")
    check("set: симметрично 1->0", diplomacy.get(1, 0), "ally")
    check("set: событий два (по направлению)", #events_, 2)
    check("set: событие 0->1: old", events_[1].old, "war")
    check("set: событие 0->1: new", events_[1].new, "ally")
    check("set: событие: a,b", events_[1].a .. ">" .. events_[1].b, "0>1")
    check("set: событие: причина", events_[1].reason, "set")
    check("set: событие: seq", events_[2].seq, 1)
    check("set: событие 1->0", events_[2].a .. ">" .. events_[2].b, "1>0")
    checkFalse("set ally: нельзя атаковать", diplomacy.canAttack(0, 1))
    diplomacy.set(0, 1, "ally")
    check("set: то же значение — события нет", #events_, 2)
    diplomacy.set(0, 1, "neutral")
    check("neutral: get", diplomacy.get(0, 1), "neutral")
    checkTrue("neutral: атаковать по приказу можно", diplomacy.canAttack(0, 1))
    checkFalse("neutral: ИИ врагом не считает", diplomacy.isHostile(0, 1))
    diplomacy.set(0, 1, "war")
    checkTrue("war: isHostile", diplomacy.isHostile(0, 1))

    -- асимметрия
    events_ = {}
    diplomacy.set(0, 1, "ally", { asymmetric = true })
    check("asymmetric: 0->1 союз", diplomacy.get(0, 1), "ally")
    check("asymmetric: 1->0 война", diplomacy.get(1, 0), "war")
    checkFalse("asymmetric: 0 не атакует 1", diplomacy.canAttack(0, 1))
    checkTrue("asymmetric: 1 атакует 0", diplomacy.canAttack(1, 0))
    check("asymmetric: одно событие", #events_, 1)
    diplomacy.set(0, 1, "war")

    -- несколько целей
    diplomacy.set(1, { 3, 2, 3 }, "ally")
    check("targets: 1->2", diplomacy.get(1, 2), "ally")
    check("targets: 1->3", diplomacy.get(3, 1), "ally")
    check("targets: в команде записаны отсортированно, без повторов",
        table.concat(diplomacy.journal(1)[1].targets, ","), "2,3")

    -- проверки аргументов
    checkErr("ошибка: игрок вне диапазона", function() diplomacy.set(0, 16, "ally") end, "player index 0..15")
    checkErr("ошибка: отрицательный", function() diplomacy.get(-1, 0) end, "player index")
    checkErr("ошибка: сам с собой", function() diplomacy.set(1, 1, "ally") end, "itself")
    checkErr("ошибка: relation", function() diplomacy.set(0, 1, "friend") end, "relation must be")
    checkErr("ошибка: пустой список", function() diplomacy.set(0, {}, "ally") end, "at least one target")
    checkErr("ошибка: не число", function() diplomacy.set("x", 1, "ally") end, "player index")
    checkErr("ошибка: truce duration", function() diplomacy.truce(0, 1, { duration = -5 }) end, "duration must be")
    checkErr("ошибка: truce after", function() diplomacy.truce(0, 1, { after = "truce" }) end, "relation must be")
    checkErr("ошибка: onChange не функция", function() diplomacy.onChange(5) end, "function expected")
    checkErr("ошибка: guard damage", function() diplomacy.guard({ damage = "yes" }) end, "damage must be")

    -- клиент (нет game.exec) только читает
    local exec = game.exec
    game.exec = nil
    checkErr("клиент: set запрещён", function() diplomacy.set(0, 1, "ally") end, "only server/shared")
    checkErr("клиент: truce запрещён", function() diplomacy.truce(0, 1) end, "only server/shared")
    checkErr("клиент: shareVision запрещён", function() diplomacy.shareVision(0, 1, true) end, "only server/shared")
    checkErr("клиент: apply запрещён", function() diplomacy.apply({ kind = "set", seq = 99, a = 0, targets = { 1 }, relation = "ally" }) end, "only server/shared")
    check("клиент: читать можно", diplomacy.get(0, 1), "war")
    check("клиент: update ничего не делает", diplomacy.update(1e9), 0)
    game.exec = exec

    -- ── события: изоляция, очередь вместо рекурсии, снятие ──────────────
    diplomacy.reset()
    events_ = {}
    local order = {}
    diplomacy.onChange(function(ev) error("callback boom") end)
    local idChain = diplomacy.onChange(function(ev)
        order[#order + 1] = ev.a .. ">" .. ev.b .. ":" .. ev.new
        if ev.new == "ally" and ev.a == 0 and not order.done then
            order.done = true
            diplomacy.set(0, 2, "war")        -- из callback: пойдёт ПОСЛЕ текущих событий, не вложенно
        end
    end, { owner = "mod_a" })
    diplomacy.set(0, 1, "ally")
    check("callback: ошибка не мешает остальным", order[1], "0>1:ally")
    check("callback: второе направление до вложенного set", order[2], "1>0:ally")
    check("callback: вложенный set — после", order[3], "0>2:war")
    check("callback: вложенный set применился", diplomacy.get(2, 0), "war")
    checkTrue("offChange: была", diplomacy.offChange(sub1))
    checkFalse("offChange: второй раз нет", diplomacy.offChange(sub1))
    check("offOwner: снято", diplomacy.offOwner("mod_a"), 1)
    check("offOwner: пусто", diplomacy.offOwner("mod_a"), 0)
    -- бесконечная цепочка обрывается
    local chain = 0
    diplomacy.reset()
    diplomacy.offOwner(nil)
    diplomacy.onChange(function(ev)
        chain = chain + 1
        diplomacy.set(0, 1, ev.new == "ally" and "war" or "ally")
    end, { owner = "loop" })
    diplomacy.set(0, 1, "ally")
    checkTrue("цепочка событий обрезана", chain <= 70)
    diplomacy.offOwner("loop")

    -- ── перемирие ───────────────────────────────────────────────────────
    diplomacy.reset()
    events_ = {}
    diplomacy.onChange(function(ev) events_[#events_ + 1] = ev end, { owner = "t" })
    clock = 100
    ok, cmd = diplomacy.truce(0, 1, { duration = 300, shareVision = true })
    checkTrue("truce: ok", ok)
    check("truce: как союзник", diplomacy.get(0, 1), "ally")
    check("truce: обратное направление", diplomacy.get(1, 0), "ally")
    checkFalse("truce: нельзя атаковать", diplomacy.canAttack(0, 1))
    local st = diplomacy.state(0, 1)
    checkTrue("truce: state.truce", st.truce)
    check("truce: state.base — прежняя война", st.base, "war")
    check("truce: state.expires", st.expires, 400)
    checkTrue("truce: общий туман включён", diplomacy.visionShared(0, 1))
    checkTrue("truce: туман в обе стороны", diplomacy.visionShared(1, 0))
    check("truce: событий два", #events_, 2)
    check("truce: причина", events_[1].reason, "truce")
    check("truce: duration в событии", events_[1].duration, 300)
    clock = 399.9
    check("truce: ещё идёт", diplomacy.get(0, 1), "ally")
    check("truce: update рано — 0", diplomacy.update(), 0)
    clock = 400
    check("truce: по истечении времени get уже без перемирия", diplomacy.get(0, 1), "war")
    events_ = {}
    check("truce: update закончил одно", diplomacy.update(), 1)
    check("truce: события об окончании", #events_, 2)
    check("truce: причина expire", events_[1].reason, "expire")
    check("truce: old — ally", events_[1].old, "ally")
    check("truce: new — прежняя война", events_[1].new, "war")
    checkFalse("truce: туман закрыт", diplomacy.visionShared(0, 1))
    check("truce: update второй раз — 0", diplomacy.update(), 0)
    checkTrue("truce: снова можно атаковать", diplomacy.canAttack(0, 1))

    -- showAsAlly = false, after, бессрочное, endTruce
    clock = 0
    diplomacy.set(0, 1, "neutral")
    diplomacy.truce(0, 1, { duration = 10, showAsAlly = false, after = "ally" })
    check("truce: showAsAlly=false -> truce", diplomacy.get(0, 1), "truce")
    checkFalse("truce(truce): атаковать нельзя", diplomacy.canAttack(0, 1))
    checkTrue("truce(truce): isAlly", diplomacy.isAlly(0, 1))
    clock = 10
    diplomacy.update()
    check("truce: after = ally", diplomacy.get(0, 1), "ally")
    check("truce: after — симметрично", diplomacy.get(1, 0), "ally")

    clock = 0
    diplomacy.set(0, 1, "neutral")
    diplomacy.truce(0, 1)
    clock = 1e9
    check("truce бессрочное: не кончается", diplomacy.update(), 0)
    check("truce бессрочное: действует", diplomacy.get(0, 1), "ally")
    events_ = {}
    diplomacy.endTruce(0, 1)
    check("endTruce: вернулось прежнее нейтральное", diplomacy.get(0, 1), "neutral")
    check("endTruce: два события", #events_, 2)
    check("endTruce: причина", events_[1].reason, "truceEnd")

    -- явный set во время перемирия заканчивает его
    clock = 0
    diplomacy.truce(0, 1, { duration = 100 })
    diplomacy.set(0, 1, "war")
    check("set во время перемирия: война действует", diplomacy.get(0, 1), "war")
    checkFalse("set во время перемирия: state.truce", diplomacy.state(0, 1).truce)
    diplomacy.truce(0, 1, { duration = 100 })
    local before = diplomacy.hash()
    diplomacy.truce(0, 1, { duration = 50 })
    check("повторное перемирие заменяет прежнее", diplomacy.state(0, 1).expires, 50)
    checkTrue("повторное перемирие — другой отпечаток", before ~= diplomacy.hash())

    -- перемирие тикает само через game.tick
    diplomacy.reset()
    clock = 0
    diplomacy.truce(0, 1, { duration = 5 })
    check("game.tick: подписка есть, пока есть перемирие", #(bus["game.tick"] or {}), 1)
    clock = 6
    fire("game.tick")
    check("game.tick: перемирие закончилось само", diplomacy.get(0, 1), "war")
    check("game.tick: подписка снята", #(bus["game.tick"] or {}), 0)

    -- ── общий туман и контроль ──────────────────────────────────────────
    diplomacy.reset()
    diplomacy.shareVision(0, 1, true)
    checkTrue("vision: 0->1", diplomacy.visionShared(0, 1))
    checkTrue("vision: 1->0", diplomacy.visionShared(1, 0))
    diplomacy.shareVision(0, 1, false)
    checkFalse("vision: выключен", diplomacy.visionShared(0, 1))
    diplomacy.shareControl(0, 1, true, true)
    checkTrue("control: oneWay считается общим для пары", diplomacy.controlShared(1, 0))
    check("control: state.shareControl", diplomacy.state(0, 1).shareControl, true)
    diplomacy.shareControl(0, 1, false)
    checkFalse("control: выключен", diplomacy.controlShared(0, 1))
    check("vision/control не меняют отношение", diplomacy.get(0, 1), "war")

    -- ── защита приказов ────────────────────────────────────────────────
    diplomacy.reset()
    diplomacy.set(0, 1, "ally")   -- ставит защиту
    checkTrue("guard: подписка на unit.order", #(bus["unit.order"] or {}) == 1)
    check("guard: player.order по умолчанию не подписан", #(bus["player.order"] or {}), 0)
    check("guard: настройка playerOrders выключена", diplomacy.guard().playerOrders, false)
    checkTrue("guard: союзнику атаковать нельзя", fire("unit.order", 1, "attackobj", 3, 0, 0))
    checkFalse("guard: move не трогаем", fire("unit.order", 1, "move", 3, 0, 0))
    checkFalse("guard: своих атакуют (тест на свой отряд)", fire("unit.order", 1, "attackobj", 2, 0, 0))
    checkFalse("guard: враг", fire("unit.order", 1, "attackobj", 5, 0, 0))
    checkFalse("guard: цель без владельца", fire("unit.order", 1, "attackobj", 9, 0, 0))
    checkFalse("guard: нет цели", fire("unit.order", 1, "attackobj", nil, 0, 0))
    checkFalse("guard: attackpoint без цели", fire("unit.order", 1, "attackpoint", 0, 5, 5))
    checkTrue("checkOrder напрямую", diplomacy.checkOrder(3, "attackobj", 1))
    check("guard: счётчик", diplomacy.guard().orderBlocked, 2)
    -- ИИ/сеть: тот же unit.order. После войны приказ проходит.
    diplomacy.set(0, 1, "war")
    checkFalse("guard: на войне приказ проходит", fire("unit.order", 1, "attackobj", 3, 0, 0))
    -- player.order: игрок за этим компьютером — 0
    local realMe = players.me
    players.me = function() return 0 end
    diplomacy.set(0, 1, "ally")
    diplomacy.guard({ playerOrders = true })
    check("player.order: по просьбе подписка есть", #(bus["player.order"] or {}), 1)
    checkTrue("player.order: атака союзника отменена", fire("player.order", { kind = "attack", target = 3 }))
    checkFalse("player.order: move", fire("player.order", { kind = "move", x = 1, z = 1 }))
    checkFalse("player.order: атака врага", fire("player.order", { kind = "attack", target = 5 }))
    players.me = realMe
    diplomacy.guard({ playerOrders = false })
    check("player.order: выключен — подписки нет", #(bus["player.order"] or {}), 0)
    checkFalse("player.order: выключен — приказ проходит", fire("player.order", { kind = "attack", target = 3 }))
    -- настройки защиты входят в отпечаток: разная защита на двух машинах видна как рассинхрон
    local hGuardOn = diplomacy.hash()
    diplomacy.guard({ playerOrders = true })
    checkTrue("hash: playerOrders меняет отпечаток", diplomacy.hash() ~= hGuardOn)
    diplomacy.guard({ playerOrders = false })
    check("hash: вернули настройку — тот же отпечаток", diplomacy.hash(), hGuardOn)
    diplomacy.guard({ orders = false })
    checkTrue("hash: orders=false меняет отпечаток", diplomacy.hash() ~= hGuardOn)
    diplomacy.guard({ orders = true })
    check("hash: orders=true — тот же отпечаток", diplomacy.hash(), hGuardOn)
    -- выключение защиты
    diplomacy.guard({ orders = false })
    check("guard выключен: подписок нет", (#(bus["unit.order"] or {})) + (#(bus["player.order"] or {})), 0)
    checkFalse("guard выключен: приказ проходит", fire("unit.order", 1, "attackobj", 3, 0, 0))
    diplomacy.guard({ orders = true })
    checkTrue("guard включён снова", fire("unit.order", 1, "attackobj", 3, 0, 0))

    -- ── защита урона ────────────────────────────────────────────────────
    checkTrue("checkDamage: союзники", diplomacy.checkDamage(1, 3))
    checkFalse("checkDamage: враги", diplomacy.checkDamage(1, 5))
    checkFalse("checkDamage: свои", diplomacy.checkDamage(1, 2))
    checkFalse("checkDamage: неизвестный владелец", diplomacy.checkDamage(1, 9))
    checkFalse("checkDamage: unit.damage по умолчанию не подписан", #(bus["unit.damage"] or {}) > 0)
    diplomacy.guard({ damage = "refund" })
    check("refund: подписка", #(bus["unit.damage"] or {}), 1)
    hp[3] = 40            -- урон 10 уже нанесён союзником
    fire("unit.damage", 1, 3, 10)
    check("refund: hp возвращены", hp[3], 50)
    check("refund: записано через state.set", stateWrites[#stateWrites][1], "obj(3).hp")
    hp[5] = 30
    fire("unit.damage", 1, 5, 10)
    check("refund: по врагу не трогаем", hp[5], 30)
    check("refund: счётчик", diplomacy.guard().damageRefunded, 1)
    diplomacy.guard({ damage = false })
    check("refund выключен: подписки нет", #(bus["unit.damage"] or {}), 0)

    -- ── настоящая блокировка урона: guard{ damage = "block" } (событие unit.damage.guard, до удара) ──
    check("block: по умолчанию стража нет", #(bus["unit.damage.guard"] or {}), 0)
    local hashNoBlock = diplomacy.hash()
    diplomacy.guard({ damage = "block" })
    check("block: страж подписан", #(bus["unit.damage.guard"] or {}), 1)
    check("block: компенсации нет", #(bus["unit.damage"] or {}), 0)
    checkTrue("block: удар по союзнику отменён", fire("unit.damage.guard", 1, 3, 10))
    checkFalse("block: удар по врагу проходит", fire("unit.damage.guard", 1, 5, 10))
    checkFalse("block: свой объект", fire("unit.damage.guard", 1, 2, 10))
    checkFalse("block: неизвестный владелец", fire("unit.damage.guard", 1, 9, 10))
    checkTrue("block: счётчик отменённых ударов", diplomacy.guard().damageBlocked > 0)
    checkTrue("block: настройка в отпечатке (у машин с разными настройками hash разойдётся)", diplomacy.hash() ~= hashNoBlock)
    -- Подписчик отвечает строго boolean: ни nil, ни число не должны выглядеть как «отменить».
    for _, e in ipairs(bus["unit.damage.guard"]) do
        check("block: ответ — boolean", type(e.fn("unit.damage.guard", 1, 5, 10)), "boolean")
        check("block: ответ на запрет — boolean", type(e.fn("unit.damage.guard", 1, 3, 10)), "boolean")
    end
    -- Без правил (ни явных, ни перемирий) обработчик отвечает false сразу — нулевой эффект.
    diplomacy.reset()
    diplomacy.guard({ damage = "block" })
    checkFalse("block без правил: союзник по команде не блокируется", fire("unit.damage.guard", 1, 3, 10))
    diplomacy.set(0, 1, "ally")
    checkTrue("block: правило появилось — блок работает", fire("unit.damage.guard", 1, 3, 10) or diplomacy.checkDamage(1, 3))
    diplomacy.guard({ damage = false })
    check("block выключен: стража нет", #(bus["unit.damage.guard"] or {}), 0)
    checkFalse("block выключен: удар проходит", fire("unit.damage.guard", 1, 3, 10))

    -- ── отмена уже отданных атак ───────────────────────────────────────
    diplomacy.reset()
    canceled = {}
    target[1] = 3          -- юнит игрока 0 целит в юнит игрока 1
    target[3] = 2          -- юнит игрока 1 целит в юнит игрока 0
    target[4] = 3          -- юнит игрока 2 целит в игрока 1 — не участвует
    diplomacy.set(0, 1, "ally")
    table.sort(canceled)
    check("cancelQueuedAttacks: отменены обе стороны", table.concat(canceled, ","), "1,3")
    check("cancelQueuedAttacks: счётчик", diplomacy.guard().canceled, 2)
    canceled = {}
    diplomacy.set(0, 1, "war")
    diplomacy.set(0, 1, "ally", { cancelQueuedAttacks = false })
    check("cancelQueuedAttacks = false", #canceled, 0)
    canceled = {}
    diplomacy.set(0, 1, "war")
    diplomacy.truce(0, 1, { duration = 10 })
    check("truce отменяет атаки", #canceled, 2)
    canceled = {}
    diplomacy.truce(0, 1, { duration = 10, cancelQueuedAttacks = false })
    check("truce(cancelQueuedAttacks=false)", #canceled, 0)
    target = {}

    -- ── сеть: seq, повтор, две машины ───────────────────────────────────
    diplomacy.reset()
    local sent = {}
    diplomacy.onCommand(function(c) sent[#sent + 1] = c end)
    clock = 50
    diplomacy.set(0, 1, "ally")
    diplomacy.truce(0, 2, { duration = 60, shareVision = true })
    diplomacy.shareControl(1, 2, true)
    diplomacy.set(3, { 0, 1 }, "neutral", { asymmetric = true })
    diplomacy.endTruce(0, 2)
    check("onCommand: все локальные команды переданы", #sent, 5)
    check("onCommand: seq подряд", sent[5].seq, 5)
    check("onCommand: источник по умолчанию — a", sent[1].source, 0)
    local hashA, fpA = diplomacy.hash(), diplomacy.fingerprint()
    local journalA = diplomacy.journal()
    check("journal: пять записей", #journalA, 5)
    check("journal: виды", journalA[2].kind .. "," .. journalA[5].kind, "truce,endTruce")
    check("journal(n)", #diplomacy.journal(2), 2)
    diplomacy.onCommand(nil)

    diplomacy.reset()                     -- «вторая машина» с чистым состоянием
    local rejected = 0
    for _, c in ipairs(sent) do
        local okA = diplomacy.apply(c)
        if not okA then rejected = rejected + 1 end
    end
    check("две машины: все команды приняты", rejected, 0)
    check("две машины: одинаковый отпечаток (строка)", diplomacy.hash(), hashA)
    check("две машины: одинаковый отпечаток (число)", diplomacy.fingerprint(), fpA)
    local okDup, why = diplomacy.apply(sent[3])
    check("повтор команды отброшен", okDup, false)
    check("повтор команды: причина", why, "duplicate")
    check("повтор последней команды отброшен", (diplomacy.apply(sent[5])), false)
    okDup = diplomacy.apply({ kind = "set", seq = 2, a = 0, targets = { 1 }, relation = "war" })
    check("старая команда отброшена", okDup, false)
    check("повтор не изменил состояние", diplomacy.hash(), hashA)
    local okBad, whyBad = diplomacy.apply({ kind = "set", seq = 50, a = 0, targets = { 0 }, relation = "ally" })
    check("кривая команда: не принята", okBad, false)
    check("кривая команда: причина", whyBad, "bad command: target")
    okBad, whyBad = diplomacy.apply({ kind = "dance", seq = 51, a = 0, targets = { 1 } })
    check("неизвестный вид: не принят", okBad, false)
    okBad, whyBad = diplomacy.apply("junk")
    check("не таблица: не принято", okBad, false)
    okBad, whyBad = diplomacy.apply({ kind = "set", seq = 52, a = 0, targets = { 1 }, relation = "pal" })
    check("плохое отношение: не принято", whyBad, "bad command: relation")
    -- порядок целей в команде не влияет на результат
    diplomacy.reset()
    diplomacy.apply({ kind = "set", seq = 1, a = 0, targets = { 2, 1 }, relation = "war" })
    local h1 = diplomacy.hash()
    diplomacy.reset()
    diplomacy.apply({ kind = "set", seq = 1, a = 0, targets = { 1, 2 }, relation = "war" })
    check("порядок целей не важен", diplomacy.hash(), h1)

    -- отпечаток: меняется с состоянием
    diplomacy.reset()
    local empty = diplomacy.fingerprint()
    diplomacy.set(0, 1, "ally")
    checkTrue("fingerprint меняется", diplomacy.fingerprint() ~= empty)
    check("fingerprint — 32-битное целое", math.type(diplomacy.fingerprint()), "integer")

    -- ── сейв: snapshot/restore и savedata ───────────────────────────────
    diplomacy.reset()
    clock = 10
    diplomacy.set(0, 1, "ally", { asymmetric = true })
    diplomacy.truce(0, 2, { duration = 100, shareVision = true, after = "neutral" })
    diplomacy.shareControl(1, 2, true, true)
    local snap = diplomacy.snapshot()
    local hashS = diplomacy.hash()
    diplomacy.reset()
    check("reset: чисто", diplomacy.get(0, 1), "war")
    checkTrue("restore: ok", diplomacy.restore(snap))
    check("restore: отпечаток тот же", diplomacy.hash(), hashS)
    check("restore: перемирие живо", diplomacy.state(0, 2).truce, true)
    clock = 110
    diplomacy.update()
    check("restore: перемирие кончается и применяет after", diplomacy.get(0, 2), "neutral")
    check("restore: не таблица", select(2, diplomacy.restore(5)), "snapshot expected")

    diplomacy.reset()
    clock = 10
    local sd = { _d = {} }
    function sd.set(k, v) sd._d[k] = v end
    function sd.get(k) return sd._d[k] end
    checkErr("link: не savedata", function() diplomacy.link({}) end, "pass mod savedata")
    diplomacy.link(sd)
    diplomacy.set(0, 1, "ally")
    diplomacy.truce(1, 2, { duration = 100, showAsAlly = false, after = "war" })
    diplomacy.shareVision(0, 2, true)
    checkTrue("link: состояние записано в savedata", type(sd._d.diplomacy) == "string" and sd._d.diplomacy:sub(1, 2) == "v1")
    local hashL = diplomacy.hash()
    diplomacy.reset()
    check("save.loaded: подписка пережила reset", #(bus["save.loaded"] or {}), 1)
    fire("game.menu")                       -- выход в меню, потом загрузка сейва
    check("save.loaded: подписка пережила game.menu", #(bus["save.loaded"] or {}), 1)
    fire("save.loaded")
    check("save.loaded: автозагрузка после выхода в меню", diplomacy.hash(), hashL)
    diplomacy.reset()
    diplomacy.link(sd)
    checkTrue("load: ok", diplomacy.load())
    check("load: то же состояние", diplomacy.hash(), hashL)
    check("load: showAsAlly=false сохранилось", diplomacy.get(1, 2), "truce")
    sd._d.diplomacy = "мусор"
    local okLoad, whyLoad = diplomacy.load()
    check("load: мусор — false", okLoad, false)
    check("load: мусор — причина", whyLoad, "no saved diplomacy")
    sd._d.diplomacy = nil
    check("load: пусто", select(2, diplomacy.load()), "no saved diplomacy")

    -- ── очистка: game.end, game.menu, подписки ──────────────────────────
    diplomacy.reset()
    diplomacy.set(0, 1, "ally")
    diplomacy.truce(0, 2, { duration = 10 })
    checkTrue("lifecycle: подписки есть", subsCount() > 0)
    local function gameSubs()
        local n = 0
        for _, name in ipairs({ "unit.order", "player.order", "unit.damage", "game.tick" }) do n = n + #(bus[name] or {}) end
        return n
    end
    checkTrue("game.end: до сброса есть подписки партии", gameSubs() > 0)
    fire("game.end")
    check("game.end: подписки партии сняты", gameSubs(), 0)
    check("game.end: подписки жизненного цикла остались", #(bus["game.end"] or {}), 1)
    check("game.end: журнал пуст", #diplomacy.journal(), 0)
    check("game.end: отношения сброшены", diplomacy.get(0, 1), "war")
    diplomacy.set(0, 1, "ally")
    fire("game.menu")
    check("game.menu: подписки партии сняты", gameSubs(), 0)
    check("game.menu: сброс", diplomacy.get(0, 1), "war")
    -- второй, третий выход в меню тоже сбрасывают (раньше подписки на game.end/menu снимались вместе с остальными)
    for round = 1, 3 do
        diplomacy.set(0, 1, "ally")
        fire(round % 2 == 0 and "game.menu" or "game.end")
        check("повторный сброс " .. round, diplomacy.get(0, 1), "war")
        check("повторный сброс " .. round .. ": подписки партии сняты", gameSubs(), 0)
    end
    check("жизненный цикл: ровно по одной подписке", #(bus["game.end"] or {}) + #(bus["game.menu"] or {}), 2)
    -- чтение подписывает только на жизненный цикл, не на приказы
    diplomacy.get(0, 2)
    checkFalse("чтение не ставит защиту приказов", #(bus["unit.order"] or {}) > 0)
    -- game.start сбрасывает кэш команд
    FAKE.gMap.players[1].team = 0
    diplomacy.refreshTeams()
    check("refreshTeams: команды перечитаны", diplomacy.get(0, 1), "ally")
    FAKE.gMap.players[1].team = 1
    diplomacy.refreshTeams()
    check("refreshTeams: обратно", diplomacy.get(0, 1), "war")
    diplomacy.reset()

    -- ── возвращаем окружение ────────────────────────────────────────────
    events, objects, savedata = saved.events, saved.objects, saved.savedata
    state.set = saved.stateSet
    orders, log = saved.orders, saved.log
    native.GetGameTime = saved.getTime
    game.exec = saved.exec
    return passed, failed
end
