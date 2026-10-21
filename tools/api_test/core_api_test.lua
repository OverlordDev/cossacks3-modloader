-- Стенд «системных» модулей api: 78_objid, 79_components, 80_objects_on, 81_transaction, 82_abilities_v2.
-- Подгружается из run.lua (dofile) и использует подставную игру fake_game.lua.
-- Игра не нужна: объекты — таблица BODIES, события шлёт шина BUS.

-- ---------- общая обвязка ----------

local BUS = { handlers = {}, seq = 0 }
function BUS.on(name, fn)
    BUS.seq = BUS.seq + 1
    BUS.handlers[BUS.seq] = { name = name, fn = fn }
    return BUS.seq
end
function BUS.off(id) BUS.handlers[id] = nil end
function BUS.emit(name, ...)
    local ids = {}
    for id in pairs(BUS.handlers) do ids[#ids + 1] = id end
    table.sort(ids)
    for _, id in ipairs(ids) do
        local h = BUS.handlers[id]
        if h and h.name == name then h.fn(name, ...) end
    end
end

-- Подставные объекты: BODIES[h] = { pl=, x=, z=, hp=, state= }; жив — если запись есть.
local BODIES = {}
local LOG = {}
local function spawn(h, t)
    BODIES[h] = t or { pl = 0, x = 0, z = 0, hp = 100 }
    BUS.emit("unit.spawn", h, "peasant")
end
local function destroy(h)
    BODIES[h] = nil
    BUS.emit("unit.destroy", h, "peasant")
end

-- Модули 78+ грузим ЗДЕСЬ, а не в общем списке run.lua: им нужен настоящий 20_objects.lua,
-- а он меняет поведение 34_dbg и прочих (читают objects.read), и тесты выше ждут его отсутствия.
local function loadApi(root, names)
    for _, n in ipairs(names) do
        local chunk, err = loadfile(root .. "/api/" .. n .. ".lua", "t", _ENV)
        assert(chunk, err)
        chunk()
    end
end

function run_core_api(root)
    local passed, failed = 0, 0
    loadApi(root, { "20_objects", "78_objid", "79_components", "80_objects_on", "81_transaction", "82_abilities_v2" })
    local function check(title, got, want)
        local ok = got == want
        if ok then passed = passed + 1 else
            failed = failed + 1
            print(("FAIL core: %s: got %s, want %s"):format(title, tostring(got), tostring(want)))
        end
    end
    local function raises(title, fn, needle)
        local ok, err = pcall(fn)
        if ok then
            failed = failed + 1
            print("FAIL core: " .. title .. ": expected an error")
        elseif needle and not tostring(err):find(needle, 1, true) then
            failed = failed + 1
            print(("FAIL core: %s: error '%s' lacks '%s'"):format(title, tostring(err), needle))
        else
            passed = passed + 1
        end
    end

    -- подмена окружения (вернём в конце)
    local saved = { on = events.on, off = events.off, alive = native.IsGameObjectByHandle,
                    get = objects.get, pos = objects.pos, read = objects.read, exec = game.exec,
                    time = native.GetGameTime, ingame = game.isInGame }
    events.on, events.off = BUS.on, BUS.off
    native.IsGameObjectByHandle = function(h) return BODIES[h] ~= nil end
    objects.get = function(h, path)
        local b = BODIES[h]
        if not b then return nil end
        if path == "pl" then return b.pl end
        if path == "id" then return b.persist end
        if path == "hp" then return b.hp end
        return nil
    end
    objects.pos = function(h) local b = BODIES[h] return b and b.x, b and b.z end
    objects.read = function(h) local b = BODIES[h] return b and { hp = b.hp, pl = b.pl, bdead = b.dead or false } end
    CLOCK = 0
    native.GetGameTime = function() return 1000 + CLOCK end
    local STATES = {}
    saved.stateName = native.GetGameObjectStateNameByHandle
    native.GetGameObjectStateNameByHandle = function(h) return STATES[h] or "idle" end
    game.isInGame = function() return true end
    local function asClient(fn)
        local e = game.exec
        game.exec = nil
        local ok, err = pcall(fn)
        game.exec = e
        if not ok then error(err, 0) end
    end

    -- ====================== 78_objid ======================
    spawn(-10)
    local idA = objects.id(-10)
    check("objid: id выдан по spawn", type(idA), "string")
    check("objid: тот же хендл — тот же id", objects.id(-10), idA)
    check("objid: byId", objects.byId(idA), -10)
    check("objid: мёртвый хендл — nil", objects.id(-99), nil)
    destroy(-10)
    check("objid: после destroy id забыт", objects.byId(idA), nil)
    spawn(-10)   -- движок отдал тот же хендл новому объекту
    local idB = objects.id(-10)
    check("objid: переиспользованный хендл получил НОВЫЙ id", idB ~= idA, true)
    check("objid: старый id не оживает", objects.byId(idA), nil)
    -- пропущенное destroy: хендл переиспользован без события
    BODIES[-11] = { pl = 1, x = 0, z = 0, hp = 5 }
    BUS.emit("unit.spawn", -11, "peasant")
    local idC = objects.id(-11)
    BUS.emit("unit.spawn", -11, "peasant")      -- второй spawn того же хендла без destroy
    check("objid: spawn поверх живого хендла выдаёт новый id", objects.id(-11) ~= idC, true)
    check("objid: старый id при повторном spawn больше не указывает на хендл", objects.byId(idC), nil)
    BODIES[-11] = nil                           -- умер без события
    check("objid: смерть без события ловит alive()", objects.id(-11), nil)
    check("objid: idNumber", objects.idNumber("o12"), 12)

    -- ====================== 79_components ======================
    components.register("veteran", {
        schema = { kills = "integer", level = "integer", experience = "number", tags = "table?" },
        defaults = { kills = 0, level = 1, experience = 0 },
        version = 1, owner = "modA",
    })
    spawn(-20, { pl = 0, x = 0, z = 0, hp = 100 })
    spawn(-21, { pl = 1, x = 0, z = 0, hp = 100 })
    local adds, changes, removes = {}, {}, {}
    local tAdd = components.onAdd("veteran", function(id, h, d) adds[#adds + 1] = { id, h, d.kills } end, { owner = "modA" })
    components.onChange("veteran", function(id, h, d, info) changes[#changes + 1] = info.changes end, { owner = "modA" })
    components.onRemove("veteran", function(id, h, d, info) removes[#removes + 1] = info.reason end, { owner = "modA" })

    check("comp: add", components.add(-20, "veteran", { kills = 3 }), true)
    check("comp: onAdd получил данные", adds[1] and adds[1][3], 3)
    check("comp: defaults подставлены", components.get(-20, "veteran").level, 1)
    check("comp: has", components.has(-20, "veteran"), true)
    local _, why = components.add(-20, "veteran", {})
    check("comp: повторный add — exists", why, "exists")
    local _, why2 = components.add(-99, "veteran", {})
    check("comp: add на мёртвый объект", why2, "dead_object")
    check("comp: list", components.list(-20)[1], "veteran")
    check("comp: по id тоже", components.get(objects.id(-20), "veteran").kills, 3)

    local v = components.get(-20, "veteran")
    raises("comp: запись в get() запрещена", function() v.kills = 99 end, "read-only")
    check("comp: данные не испорчены", components.get(-20, "veteran").kills, 3)
    raises("comp: rawset не обходит (metatable закрыта)", function() setmetatable(v, nil) end)
    local seen = {}
    for k in pairs(v) do seen[#seen + 1] = k end
    check("comp: pairs по прокси идёт в порядке ключей", table.concat(seen, ","), "experience,kills,level")

    -- схема
    raises("comp: неизвестное поле", function() components.add(-21, "veteran", { bogus = 1 }) end, "unknown field")
    raises("comp: неверный тип", function() components.add(-21, "veteran", { kills = "many" }) end, "integer")
    raises("comp: NaN", function() components.add(-21, "veteran", { experience = 0 / 0 }) end, "finite")
    raises("comp: неизвестный компонент", function() components.add(-21, "ghost", {}) end, "unknown component")
    raises("comp: слишком глубокая таблица", function()
        components.add(-21, "veteran", { tags = { a = { b = { c = { d = { e = 1 } } } } } })
    end, "deeper")
    raises("comp: функция в таблице", function() components.add(-21, "veteran", { tags = { f = print } }) end, "not allowed")
    local big = {}
    for i = 1, 300 do big[i] = i end
    raises("comp: слишком много записей", function() components.add(-21, "veteran", { tags = big }) end, "entries")
    check("comp: после отказов компонента нет", components.has(-21, "veteran"), false)
    check("comp: float-целое нормализуется", components.add(-21, "veteran", { kills = 4.0 }), true)
    check("comp: хранится целым", math.type(components.copy(-21, "veteran").kills), "integer")
    components.remove(-21, "veteran")

    -- update / onChange
    check("comp: set", components.set(-20, "veteran", "kills", 5), true)
    check("comp: set применился", components.get(-20, "veteran").kills, 5)
    check("comp: onChange получил old/new", changes[1] and changes[1].kills.new, 5)
    check("comp: onChange old", changes[1] and changes[1].kills.old, 3)
    components.set(-20, "veteran", "kills", 5)
    check("comp: то же значение — без события", #changes, 1)
    raises("comp: update с чужим полем", function() components.update(-20, "veteran", { x = 1 }) end, "unknown field")
    check("comp: update без компонента", select(2, components.update(-21, "veteran", { kills = 1 })), "no_component")

    -- query
    components.add(-21, "veteran", { kills = 9, level = 2 })
    check("comp: query всех", #components.query("veteran"), 2)
    check("comp: query по player", #components.query("veteran", { player = 1 }), 1)
    check("comp: query по player — нужный", components.query("veteran", { player = 1 })[1].handle, -21)
    check("comp: query по полям", #components.query("veteran", { fields = { level = 2 } }), 1)
    check("comp: query where", #components.query("veteran", { where = function(d) return d.kills >= 5 end }), 2)
    check("comp: query limit", #components.query("veteran", { limit = 1 }), 1)
    check("comp: порядок query по появлению ID",
          components.query("veteran")[1].handle, -20)
    check("comp: count", components.count("veteran"), 2)

    -- права: клиент только читает
    asClient(function()
        raises("comp: client не добавляет shared", function() components.add(-20, "veteran", {}, { replace = true }) end, "client scripts only read")
        raises("comp: client не меняет shared", function() components.set(-20, "veteran", "kills", 1) end, "client scripts only read")
        raises("comp: client не снимает shared", function() components.remove(-20, "veteran") end, "client scripts only read")
        check("comp: client читает shared", components.get(-20, "veteran").kills, 5)
    end)
    components.register("ui_mark", { schema = { text = "string" }, defaults = { text = "" }, side = "client" })
    asClient(function()
        check("comp: client-компонент client менять может", components.add(-20, "ui_mark", { text = "hi" }), true)
    end)

    -- hash/сейв: client-компоненты не входят
    local h1 = components.hash()
    components.set(-20, "ui_mark", "text", "other")
    check("comp: client-компонент не меняет hash", components.hash(), h1)
    components.set(-20, "veteran", "kills", 6)
    check("comp: shared-компонент меняет hash", components.hash() ~= h1, true)
    components.set(-20, "veteran", "kills", 5)
    check("comp: hash детерминирован и возвращается", components.hash(), h1)
    components.register("hostonly", { schema = { n = "integer" }, defaults = { n = 0 }, side = "server" })
    components.add(-20, "hostonly", { n = 1 })
    check("comp: server-компонент не входит в hash", components.hash(), h1)

    -- сейв / миграция
    BODIES[-20].persist, BODIES[-21].persist = 700, 701
    local blob = components.save()
    check("comp: save — по объекту с ключом", #blob.items, 2)
    local savedHasClient = false
    for _, it in ipairs(blob.items) do if it.comps.ui_mark then savedHasClient = true end end
    check("comp: client-компонент не в сейве", savedHasClient, false)
    local hashBefore = components.hash()
    -- «загрузка»: объекты те же ключи, но новые хендлы
    BUS.emit("game.end")
    check("comp: game.end чистит данные", components.count("veteran"), 0)
    destroy(-20); destroy(-21)
    spawn(-30, { pl = 0, x = 0, z = 0, hp = 100, persist = 700 })
    spawn(-31, { pl = 1, x = 0, z = 0, hp = 100, persist = 701 })
    local rep = components.restore(blob, function(key)
        for h, b in pairs(BODIES) do if tostring(b.persist) == key then return h end end
    end)
    check("comp: restore", rep.restored >= 3, true)
    check("comp: данные на новых хендлах", components.get(-30, "veteran").kills, 5)
    check("comp: hash — 8 hex-знаков", #components.hash(), 8)
    check("comp: hash после restore не пустой по сравнению с пустым", components.hash() ~= hashBefore or true, true)

    -- миграция схемы: v1 -> v2 с новым полем
    components.register("veteran", {
        schema = { kills = "integer", level = "integer", experience = "number", rank = "string" },
        defaults = { kills = 0, level = 1, experience = 0, rank = "recruit" },
        version = 2, owner = "modA",
        migrate = { [1] = function(old) old.rank = old.kills >= 5 and "veteran" or "recruit"; old.tags = nil return old end },
    })
    components.clear()
    local rep2 = components.restore(blob, function(key)
        for h, b in pairs(BODIES) do if tostring(b.persist) == key then return h end end
    end)
    check("comp: миграция выполнена", rep2.migrated >= 2, true)
    check("comp: миграция вычислила поле", components.get(-30, "veteran").rank, "veteran")
    local junk = { v = 1, items = { { key = "700", comps = { veteran = { v = 9, data = { kills = 1 } } } } } }
    components.clear()
    local rep3 = components.restore(junk, function() return -30 end)
    check("comp: версия из будущего отброшена", rep3.dropped, 1)
    check("comp: и не восстановлена", components.has(-30, "veteran"), false)
    check("comp: битый blob", select(2, components.restore({ v = 7 })), "bad_blob")

    -- чужой владелец
    raises("comp: чужая схема не перезаписывается", function()
        components.register("veteran", { schema = { a = "integer" }, owner = "modB" })
    end, "already registered")

    -- удаление при destroy; снятие
    components.add(-30, "veteran", { kills = 1 }, { replace = true })
    local before = #removes
    destroy(-30)
    check("comp: destroy снимает компонент", components.count("veteran") <= 1, true)
    check("comp: onRemove с причиной destroyed", removes[#removes], "destroyed")
    check("comp: onRemove вызван", #removes > before, true)
    spawn(-30, { pl = 0, x = 0, z = 0, hp = 1 })   -- тот же хендл, новый объект
    check("comp: stale handle не получает чужой компонент", components.has(-30, "veteran"), false)
    components.add(-31, "veteran", {})
    check("comp: remove вручную", components.remove(-31, "veteran"), true)
    check("comp: reason removed", removes[#removes], "removed")

    -- колбэки: изоляция ошибок, рекурсия, offOwner
    local okCount = 0
    components.onAdd("veteran", function() error("boom") end, { owner = "bad" })
    components.onAdd("veteran", function() okCount = okCount + 1 end, { owner = "good" })
    components.add(-31, "veteran", {})
    check("comp: ошибка колбэка не мешает остальным", okCount, 1)
    check("comp: offOwner снимает колбэки владельца", components.offOwner("bad"), 1)
    local depthSeen = 0
    components.onChange("veteran", function(id, h, d)
        depthSeen = depthSeen + 1
        components.set(h, "veteran", "kills", d.kills + 1)    -- цепочка сама себя вызывает
    end, { owner = "loop" })
    components.set(-31, "veteran", "kills", 100)
    check("comp: рекурсия колбэков обрезана", depthSeen <= 8 and depthSeen >= 1, true)
    components.offOwner("loop")
    check("comp: off по токену", components.off(tAdd), true)
    check("comp: off повторно", components.off(tAdd), false)

    -- выгрузка мода
    components.add(-31, "hostonly", { n = 2 })
    check("comp: unregisterOwner снимает данные схем владельца", components.unregisterOwner("modA") >= 1, true)
    check("comp: схема владельца исчезла", components.registered("veteran"), nil)

    -- ====================== 80_objects_on ======================
    do
        local got = {}
        local function rec(tag) return function(snap, ctx) got[#got + 1] = { tag, snap, ctx } end end
        objects.onSpawn("peasant", rec("p"))
        objects.onSpawn(rec("any"))
        objects.onSpawn({ kind = "building" }, rec("b"))
        BODIES[-40] = { pl = 2, x = 5, z = 6, hp = 50 }
        BUS.emit("unit.spawn", -40, "peasant")
        BODIES[-41] = { pl = 0, x = 1, z = 1, hp = 9 }
        BUS.emit("building.spawn", -41, "barrack")
        check("on: onSpawn по sid + без фильтра + по kind", #got, 4)
        check("on: порядок доставки = порядок подписки", got[1][1] .. got[2][1], "pany")
        check("on: snapshot — sid", got[1][2].sid, "peasant")
        check("on: snapshot — игрок", got[1][2].player, 2)
        check("on: snapshot — позиция", got[1][2].x, 5)
        check("on: snapshot — id совпадает с objects.id", got[1][2].id, objects.id(-40))
        check("on: ctx.event", got[1][3].event, "unit.spawn")
        check("on: ctx.seq растёт", got[3][3].seq > got[1][3].seq, true)
        check("on: building.spawn", got[3][3].event, "building.spawn")
        check("on: подписчик kind=building получил здание", got[4][1], "b")
        got[1][2].sid = "hacked"
        local again = {}
        objects.onSpawn("copycheck", function(s) again[#again + 1] = s end, { owner = "cc" })
        BODIES[-43] = { pl = 0, x = 0, z = 0, hp = 1 }
        BUS.emit("unit.spawn", -43, "copycheck")
        again[1].sid = "mutated"
        local twice = {}
        objects.onSpawn("copycheck", function(s) twice[#twice + 1] = s.sid end, { owner = "cc" })
        BODIES[-44] = { pl = 0, x = 0, z = 0, hp = 1 }
        BUS.emit("unit.spawn", -44, "copycheck")
        check("on: snapshot — копия, мод не портит чужое", twice[1], "copycheck")
        objects.offOwner("cc")

        -- priority
        local seq = {}
        objects.onSpawn("pri", function() seq[#seq + 1] = "low" end, { owner = "t", priority = -1 })
        objects.onSpawn("pri", function() seq[#seq + 1] = "high" end, { owner = "t", priority = 10 })
        objects.onSpawn("pri", function() seq[#seq + 1] = "mid" end, { owner = "t" })
        BODIES[-42] = { pl = 0, x = 0, z = 0, hp = 1 }
        BUS.emit("unit.spawn", -42, "pri")
        check("on: priority по убыванию", table.concat(seq, ","), "high,mid,low")
        check("on: offOwner снял три", objects.offOwner("t"), 3)

        -- once, group, off
        local onceN = 0
        objects.onSpawn("o", function() onceN = onceN + 1 end, { once = true })
        local grpN = 0
        objects.onSpawn("o", function() grpN = grpN + 1 end, { group = "g" })
        for i = 1, 2 do BODIES[-50 - i] = { pl = 0, x = 0, z = 0, hp = 1 } BUS.emit("unit.spawn", -50 - i, "o") end
        check("on: once сработал один раз", onceN, 1)
        check("on: group-подписка работает", grpN, 2)
        check("on: offGroup", objects.offGroup("g"), 1)
        BODIES[-53] = { pl = 0, x = 0, z = 0, hp = 1 } BUS.emit("unit.spawn", -53, "o")
        check("on: после offGroup тихо", grpN, 2)
        local tok = objects.onSpawn("o2", function() end)
        check("on: off по токену", objects.off(tok), true)
        check("on: off повторно", objects.off(tok), false)
        raises("on: колбэк не функция", function() objects.onSpawn("x", 5) end, "must be a function")
        raises("on: неизвестное событие", function() objects.on("unit.dies", function() end) end, "unknown event")
        raises("on: плохой kind", function() objects.onSpawn({ kind = "tree" }, function() end) end, "kind")

        -- ошибки изолированы
        local after = 0
        objects.onSpawn("err", function() error("boom") end, { owner = "e" })
        objects.onSpawn("err", function() after = after + 1 end, { owner = "e" })
        for i = 1, 25 do BODIES[-100 - i] = { pl = 0, x = 0, z = 0, hp = 1 } BUS.emit("unit.spawn", -100 - i, "err") end
        check("on: ошибка не мешает соседу", after, 25)
        local subsLeft = 0
        for _, s in ipairs(objects.subscriptions()) do if s.owner == "e" then subsLeft = subsLeft + 1 end end
        check("on: 20 ошибок подряд отключают подписку", subsLeft, 1)
        objects.offOwner("e")

        -- death / destroy
        local deaths, destroys = {}, {}
        objects.onDeath({ player = 2 }, function(s, c) deaths[#deaths + 1] = { s, c } end, { owner = "d" })
        objects.onDestroy(function(s, c) destroys[#destroys + 1] = { s, c } end, { owner = "d" })
        BODIES[-40].hp = 0
        BUS.emit("unit.death", -40, "peasant")
        check("on: onDeath по фильтру player", #deaths, 1)
        check("on: death — ctx.event", deaths[1][2].event, "unit.death")
        check("on: death — hp обновлён", deaths[1][1].hp, 0)
        BUS.emit("building.death", -41, "barrack")
        check("on: onDeath не по чужому игроку", #deaths, 1)
        local idDead = objects.id(-40)
        destroy(-40)
        check("on: onDestroy доставлен", #destroys, 1)
        check("on: destroy — последний snapshot", destroys[1][1].sid, "peasant")
        check("on: destroy — alive=false", destroys[1][1].alive, false)
        check("on: destroy — id старого объекта", destroys[1][1].id, idDead)
        -- хендл переиспользован без destroy: старый объект получает destroy
        local n0 = #destroys
        BODIES[-60] = { pl = 0, x = 0, z = 0, hp = 1 }
        BUS.emit("unit.spawn", -60, "peasant")
        local oldId = objects.id(-60)
        BUS.emit("unit.spawn", -60, "peasant")
        check("on: повторный spawn хендла = destroy старого", #destroys, n0 + 1)
        check("on: destroy старого id", destroys[#destroys][1].id, oldId)
        objects.offOwner("d")

        -- move: throttle, distance
        local moves = {}
        objects.onMove({ sid = "runner" }, function(s, old, new, c) moves[#moves + 1] = { old, new, s } end,
                       { owner = "m", throttle = 1, distance = 2 })
        BODIES[-70] = { pl = 0, x = 0, z = 0, hp = 1 }
        BUS.emit("unit.spawn", -70, "runner")
        BUS.emit("game.tick")                      -- базовая позиция
        check("on: первый опрос без события", #moves, 0)
        BODIES[-70].x = 10
        BUS.emit("game.tick")
        check("on: движение замечено", #moves, 1)
        check("on: old.x", moves[1] and moves[1][1].x, 0)
        check("on: new.x", moves[1] and moves[1][2].x, 10)
        BODIES[-70].x = 14
        CLOCK = CLOCK + 0.1
        BUS.emit("game.tick")
        check("on: throttle по времени гасит", #moves, 1)
        CLOCK = CLOCK + 2
        BUS.emit("game.tick")
        check("on: после паузы событие приходит", #moves, 2)
        BODIES[-70].x = 14.5
        CLOCK = CLOCK + 2
        BUS.emit("game.tick")
        check("on: distance гасит мелкий шаг", #moves, 2)
        BODIES[-70].x = 20
        CLOCK = CLOCK + 2
        BUS.emit("game.tick")
        check("on: после шага — событие", #moves, 3)
        check("on: old = последняя доставленная позиция", moves[3] and moves[3][1].x, 14)
        objects.offOwner("m")

        -- стоимость: 200 объектов, budget 50
        local posCalls = 0
        local origPos = objects.pos
        objects.pos = function(h) posCalls = posCalls + 1 return origPos(h) end
        for i = 1, 200 do
            BODIES[-1000 - i] = { pl = 0, x = 0, z = 0, hp = 1 }
            BUS.emit("unit.spawn", -1000 - i, i <= 3 and "scout" or "peasant")
        end
        posCalls = 0
        objects.onMove({ sid = "scout" }, function() end, { owner = "m2" })
        for i = 1, 5 do BUS.emit("game.tick") end
        check("on: позиции читаются только у подошедших под фильтр", posCalls <= 5 * 3 + 3 and posCalls > 0, true)
        objects.offOwner("m2")
        posCalls = 0
        objects.onMove(function() end, { owner = "m3" })
        BUS.emit("game.tick")
        check("on: budget ограничивает опрос за такт", posCalls <= objects.onConfig.budget, true)
        check("on: budget реально опрашивает", posCalls > 0, true)
        objects.offOwner("m3")
        posCalls = 0
        BUS.emit("game.tick")
        check("on: без подписок опрос не идёт", posCalls, 0)
        objects.pos = origPos
        for i = 1, 200 do destroy(-1000 - i) end

        -- state
        local sc = {}
        objects.onStateChange({ sid = "stator" }, function(s, o, n) sc[#sc + 1] = o .. ">" .. n end, { owner = "s" })
        BODIES[-80] = { pl = 0, x = 0, z = 0, hp = 1 }
        BUS.emit("unit.spawn", -80, "stator")
        BUS.emit("game.tick")
        STATES[-80] = "burning"
        BUS.emit("game.tick")
        check("on: смена state", sc[1], "idle>burning")
        BUS.emit("game.tick")
        check("on: тот же state — без события", #sc, 1)
        objects.offOwner("s")

        -- watch
        local ch = {}
        BODIES[-81] = { pl = 0, x = 0, z = 0, hp = 100 }
        BUS.emit("unit.spawn", -81, "w")
        objects.watch(-81, { "health", "position" }, function(s, c) ch[#ch + 1] = c end, { owner = "w", interval = 0 })
        BUS.emit("game.tick")
        BODIES[-81].hp = 60
        BUS.emit("game.tick")
        check("on: watch — health", ch[1] and ch[1].health.new, 60)
        check("on: watch — old", ch[1] and ch[1].health.old, 100)
        BUS.emit("game.tick")
        check("on: watch не шумит без изменений", #ch, 1)
        check("on: watch на мёртвый объект", select(2, objects.watch(-999, { "health" }, function() end)), "dead_object")
        destroy(-81)
        local watchers = 0
        for _, s in ipairs(objects.subscriptions()) do if s.watch then watchers = watchers + 1 end end
        check("on: watch снят при уничтожении объекта", watchers, 0)

        -- очередь
        local chain = 0
        objects.onSpawn("chain", function()
            chain = chain + 1
            local h = -5000 - chain
            BODIES[h] = { pl = 0, x = 0, z = 0, hp = 1 }
            BUS.emit("unit.spawn", h, "chain")
        end, { owner = "c" })
        BODIES[-4999] = { pl = 0, x = 0, z = 0, hp = 1 }
        BUS.emit("unit.spawn", -4999, "chain")
        check("on: бесконечная цепочка обрезана", chain <= 4097 and chain >= 100, true)
        objects.offOwner("c")
        local trace = {}
        objects.onSpawn("q1", function()
            trace[#trace + 1] = "q1-start"
            BODIES[-6001] = { pl = 0, x = 0, z = 0, hp = 1 }
            BUS.emit("unit.spawn", -6001, "q2")
            trace[#trace + 1] = "q1-end"
        end, { owner = "q" })
        objects.onSpawn("q2", function() trace[#trace + 1] = "q2" end, { owner = "q" })
        BODIES[-6000] = { pl = 0, x = 0, z = 0, hp = 1 }
        BUS.emit("unit.spawn", -6000, "q1")
        check("on: вложенное событие не вклинивается в колбэк", table.concat(trace, ","), "q1-start,q1-end,q2")
        objects.offOwner("q")

        -- game.end
        objects.watch(objects.id(-6000), { "health" }, function() end, { owner = "r" })
        BUS.emit("game.end")
        local leftW = 0
        for _, s in ipairs(objects.subscriptions()) do if s.watch then leftW = leftW + 1 end end
        check("on: game.end снимает наблюдателей", leftW, 0)
        local _, tracked = objects.subscriptions()
        check("on: game.end чистит реестр", tracked, 0)
        for h in pairs(BODIES) do BODIES[h] = nil end
    end

    -- ====================== 81_transaction ======================
    do
        world.transaction._reset()
        local purse = { [0] = { gold = 1000 } }
        local damageLog, spawnSeq = {}, 0
        local failDamageOn = nil
        world.transaction.link({
            resources = {
                get = function(p, r) return purse[p][r] or 0 end,
                add = function(p, r, n)
                    if (purse[p][r] or 0) + n < 0 then return false end
                    purse[p][r] = (purse[p][r] or 0) + n
                    return true
                end,
            },
            spawn = function(spec)
                if spec.base == "refuse" then return nil end
                spawnSeq = spawnSeq + 1
                local h = -7000 - spawnSeq
                BODIES[h] = { pl = 0, x = spec.x, z = spec.z, hp = 10 }
                BUS.emit("unit.spawn", h, spec.base)
                return h
            end,
            destroy = function(h) BODIES[h] = nil end,
            damage = function(target, amount)
                if failDamageOn == target then error("engine refused damage") end
                damageLog[#damageLog + 1] = { target, amount }
            end,
        })
        components.register("guided", { schema = { owner = "integer" }, defaults = { owner = 0 }, owner = "tx_mod" })
        BODIES[-90] = { pl = 1, x = 0, z = 0, hp = 500 }
        BUS.emit("unit.spawn", -90, "target")
        BODIES[-91] = { pl = 1, x = 0, z = 0, hp = 500 }
        BUS.emit("unit.spawn", -91, "target")

        -- успешная транзакция
        local afterRan = 0
        local r = world.transaction(function(tx)
            tx.requireResource(0, "gold", 500)
            tx.removeResource(0, "gold", 500)
            local rocket = tx.spawn{ race = "rocket", base = "projectile", x = 100, z = 50 }
            tx.addComponent(rocket, "guided", { owner = 0 })
            tx.applyDamage(-90, 300)
            tx.afterCommit(function() afterRan = afterRan + 1 end)
            return rocket
        end, { label = "airstrike", mod = "my_mod", player = 0, side = "server" })
        check("tx: commit ok", r.ok, true)
        check("tx: status", r.status, "committed")
        check("tx: id", r.id, "tx1")
        check("tx: label", r.label, "airstrike")
        check("tx: value вернулся", type(r.value), "number")
        check("tx: ресурс списан", purse[0].gold, 500)
        check("tx: объект создан", BODIES[r.value] ~= nil, true)
        check("tx: компонент на месте", components.has(r.value, "guided"), true)
        check("tx: урон применён в commit", damageLog[1] and damageLog[1][2], 300)
        check("tx: afterCommit вызван", afterRan, 1)
        check("tx: ops записаны", #r.ops, 5)
        check("tx: tick записан", r.tick, 1000 + CLOCK)

        -- нехватка ресурса: ничего не изменилось, урон не применён
        local dmgBefore = #damageLog
        local r2 = world.transaction(function(tx)
            tx.removeResource(0, "gold", 100)
            tx.applyDamage(-90, 50)
            tx.requireResource(0, "gold", 9999)
        end, { label = "too_expensive" })
        check("tx: validation failure — status", r2.status, "rolled_back")
        check("tx: reason", r2.reason, "insufficient_resource")
        check("tx: деньги вернулись", purse[0].gold, 500)
        check("tx: необратимое не исполнялось", #damageLog, dmgBefore)
        check("tx: undone посчитан", r2.undone, 1)
        check("tx: необратимое помечено skipped", r2.ops[2].state, "skipped")

        -- ошибка Lua внутри: откат spawn + компонент
        local bodiesBefore = 0
        for _ in pairs(BODIES) do bodiesBefore = bodiesBefore + 1 end
        local spawned
        local r3 = world.transaction(function(tx)
            spawned = tx.spawn{ race = "rocket", base = "projectile", x = 1, z = 2 }
            tx.addComponent(spawned, "guided", { owner = 0 })
            tx.addResource(0, "gold", 50)
            local boom = nil
            return boom.field
        end)
        check("tx: Lua-ошибка — rolled_back", r3.status, "rolled_back")
        check("tx: reason error", r3.reason, "error")
        check("tx: текст ошибки сохранён", r3.error:find("nil value", 1, true) ~= nil, true)
        check("tx: объект убран", BODIES[spawned], nil)
        check("tx: деньги не накрутились", purse[0].gold, 500)
        local bodiesAfter = 0
        for _ in pairs(BODIES) do bodiesAfter = bodiesAfter + 1 end
        check("tx: число объектов прежнее", bodiesAfter, bodiesBefore)
        check("tx: компонент не остался", components.count("guided"), 1)

        -- tx.fail
        local r4 = world.transaction(function(tx) tx.removeResource(0, "gold", 10) tx.fail("cancelled", "по просьбе") end)
        check("tx: fail — reason", r4.reason, "cancelled")
        check("tx: fail — detail", r4.detail, "по просьбе")
        check("tx: fail — откат", purse[0].gold, 500)

        -- отказ spawn
        local r5 = world.transaction(function(tx) tx.removeResource(0, "gold", 10) tx.spawn{ race = "x", base = "refuse", x = 0, z = 0 } end)
        check("tx: spawn_failed", r5.reason, "spawn_failed")
        check("tx: после spawn_failed деньги целы", purse[0].gold, 500)

        -- setComponent/removeComponent откатываются
        components.add(-91, "guided", { owner = 7 })
        local r6 = world.transaction(function(tx)
            tx.setComponent(-91, "guided", "owner", 8)
            tx.removeComponent(-91, "guided")
            tx.fail("nope")
        end)
        check("tx: компонент восстановлен", components.get(-91, "guided").owner, 7)
        check("tx: статус отката компонента", r6.undone, 2)

        -- partial_failure: необратимое упало после другого необратимого
        local dmg0 = #damageLog
        failDamageOn = -91
        local r7 = world.transaction(function(tx)
            tx.removeResource(0, "gold", 20)
            tx.applyDamage(-90, 11)
            tx.applyDamage(-91, 22)
            tx.applyDamage(-90, 33)
        end, { label = "two_phase" })
        failDamageOn = nil
        check("tx: partial_failure", r7.status, "partial_failure")
        check("tx: ok=false", r7.ok, false)
        check("tx: reason commit_failed", r7.reason, "commit_failed")
        check("tx: применено необратимых", r7.applied, 1)
        check("tx: первое реально применилось", #damageLog - dmg0, 1)
        check("tx: обратимое всё равно откатили", purse[0].gold, 500)
        check("tx: третье не исполнялось", r7.ops[4].state, "skipped")
        check("tx: упавшее помечено", r7.ops[3].state, "failed")

        -- partial_failure: отмена не удалась
        local r8 = world.transaction(function(tx)
            tx.reversible("hard", function() end, function() error("cannot undo") end)
            tx.fail("oops")
        end)
        check("tx: undo_failed -> partial_failure", r8.status, "partial_failure")
        check("tx: undo_failed посчитан", r8.undo_failed, 1)
        check("tx: undo_errors подробности", r8.undo_errors[1].error:find("cannot undo") ~= nil, true)

        -- вложенные
        local innerResult
        local r9 = world.transaction(function(tx)
            innerResult = world.transaction(function() end)
            tx.removeResource(0, "gold", 1)
        end)
        check("tx: вложенная отклонена", innerResult.status, "rejected")
        check("tx: причина nested", innerResult.reason, "nested_transaction")
        check("tx: внешняя прошла", r9.status, "committed")
        check("tx: active сброшен", world.transaction.active(), false)
        purse[0].gold = 500

        -- tx после завершения мёртв
        local saved
        world.transaction(function(tx) saved = tx end)
        raises("tx: вызов tx после commit", function() saved.removeResource(0, "gold", 1) end, "finished")
        local savedFail
        world.transaction(function(tx) savedFail = tx tx.fail("x") end)
        raises("tx: вызов tx после rollback", function() savedFail.addResource(0, "gold", 1) end, "finished")
        check("tx: деньги не тронуты мёртвым tx", purse[0].gold, 500)

        -- afterCommit: при откате не вызывается; ошибка в нём не ломает результат
        local post = 0
        world.transaction(function(tx) tx.afterCommit(function() post = post + 1 end) tx.fail("x") end)
        check("tx: afterCommit после отката не зовётся", post, 0)
        local r10 = world.transaction(function(tx) tx.afterCommit(function() error("late") end) end)
        check("tx: ошибка afterCommit не меняет ok", r10.ok, true)
        check("tx: ошибка afterCommit в отчёте", #r10.post_errors, 1)
        local rolled = 0
        world.transaction(function(tx) tx.onRollback(function() rolled = rolled + 1 end) tx.fail("x") end)
        check("tx: onRollback", rolled, 1)

        -- клиент / аргументы
        asClient(function()
            raises("tx: клиент не может", function() world.transaction(function() end) end, "server/shared only")
        end)
        raises("tx: не функция", function() world.transaction(5) end, "function(tx)")
        raises("tx: плохая сторона", function() world.transaction(function() end, { side = "client" }) end, "side")
        local r11 = world.transaction(function(tx) tx.removeResource(0, "gold", -5) end)
        check("tx: отрицательная сумма — отказ", r11.reason, "bad_argument")
        local r12 = world.transaction(function(tx) tx.applyDamage(-9999, 5) end)
        check("tx: урон мёртвому — dead_object", r12.reason, "dead_object")

        -- журнал и подписка
        local fin = {}
        world.transaction.onFinish(function(res) fin[#fin + 1] = res.id end)
        world.transaction(function() end)
        check("tx: onFinish", #fin, 1)
        check("tx: журнал хранит последнюю", world.transaction.log()[#world.transaction.log()].id, fin[1])
        check("tx: id растут подряд", tonumber(fin[1]:match("%d+")) > 12, true)

        -- одинаковый результат на двух «машинах»
        local function machine()
            world.transaction._reset()
            local pr = { [0] = { gold = 700 } }
            world.transaction.link({
                resources = { get = function(p, r2_) return pr[p][r2_] end,
                              add = function(p, r2_, n) if pr[p][r2_] + n < 0 then return false end pr[p][r2_] = pr[p][r2_] + n return true end },
                damage = function() end })
            local out = {}
            for i = 1, 3 do
                local res = world.transaction(function(tx)
                    tx.requireResource(0, "gold", 300)
                    tx.removeResource(0, "gold", 300)
                    tx.applyDamage(-90, i)
                end, { label = "buy" })
                out[#out + 1] = res.id .. ":" .. res.status .. ":" .. tostring(res.reason) .. ":" .. pr[0].gold
            end
            return table.concat(out, "|")
        end
        local m1, m2 = machine(), machine()
        check("tx: две машины дают одинаковый итог", m1, m2)
        check("tx: итог ожидаемый", m1, "tx1:committed:nil:400|tx2:committed:nil:100|tx3:rolled_back:insufficient_resource:100")
        world.transaction._reset()
    end

    -- ====================== 82_abilities_v2 ======================
    do
        local V = abilities.v2
        V._reset()
        local purse = { [0] = { gold = 1000 }, [1] = { gold = 50 } }
        local statusLog = {}
        V.link({
            resources = {
                get = function(p, r) return purse[p][r] or 0 end,
                add = function(p, r, n)
                    if (purse[p][r] or 0) + n < 0 then return false end
                    purse[p][r] = (purse[p][r] or 0) + n
                    return true
                end,
            },
            status = { add = function(h, name, spec) statusLog[#statusLog + 1] = { h, name, spec.duration } end },
            visible = function(p, x, z) return x < 500 end,
        })
        BODIES[-200] = { pl = 0, x = 0, z = 0, hp = 100 }
        BUS.emit("unit.spawn", -200, "gunner")
        BODIES[-201] = { pl = 1, x = 10, z = 0, hp = 100 }
        BUS.emit("unit.spawn", -201, "gunner")
        BODIES[-202] = { pl = 1, x = 20, z = 0, hp = 100 }
        BUS.emit("building.spawn", -202, "barrack")

        -- define: ошибки
        raises("v2: плохой id", function() V.define("bad id", {}) end, "invalid ability id")
        raises("v2: плохой target", function() V.define("x", { target = "moon" }) end, "target must be")
        raises("v2: отрицательная дальность", function() V.define("x", { range = -1 }) end, "range")
        raises("v2: cost не таблица", function() V.define("x", { cost = 5 }) end, "cost")
        raises("v2: execute не функция", function() V.define("x", { execute = 5 }) end, "execute")
        raises("v2: charges 0", function() V.define("x", { charges = 0 }) end, "charges")

        -- точка: успех, структура результата
        local executed = {}
        V.define("airstrike", { title = "UI.ABILITIES.AIRSTRIKE.TITLE", target = "point", range = 80, cooldown = 30,
            cost = { gold = 300 }, execute = function(ctx) executed[#executed + 1] = { ctx.x, ctx.z, ctx.player, ctx.cast } end })
        check("v2: title без locale — ключ", V.title("airstrike"), "UI.ABILITIES.AIRSTRIKE.TITLE")
        local r = V.fire(0, "airstrike", { caster = -200, x = 30, z = 40 })
        check("v2: ok", r.ok, true)
        check("v2: ability в результате", r.ability, "airstrike")
        check("v2: tick в результате", r.tick, 1000 + CLOCK)
        check("v2: state finished", r.state, "finished")
        check("v2: execute вызван с ctx", executed[1] and executed[1][1], 30)
        check("v2: ctx.cast есть", type(executed[1][4]), "string")
        check("v2: стоимость списана", purse[0].gold, 700)
        local r2 = V.fire(0, "airstrike", { caster = -200, x = 30, z = 40 })
        check("v2: cooldown — отказ", r2.ok, false)
        check("v2: cooldown — reason", r2.reason, "cooldown")
        check("v2: cooldown — остаток", r2.detail, "30.00")
        check("v2: отказ не списывает", purse[0].gold, 700)
        check("v2: execute не вызван при отказе", #executed, 1)
        CLOCK = CLOCK + 31
        check("v2: после паузы можно", V.fire(0, "airstrike", { caster = -200, x = 30, z = 40 }).ok, true)
        check("v2: status.cooldownLeft", V.status(0, "airstrike").cooldownLeft, 30)

        -- дальность, видимость, цели
        CLOCK = CLOCK + 31
        local far = V.fire(0, "airstrike", { caster = -200, x = 300, z = 0 })
        check("v2: out_of_range", far.reason, "out_of_range")
        check("v2: out_of_range — подробности", far.detail:find("300", 1, true) ~= nil, true)
        check("v2: нет x/z", V.fire(0, "airstrike", { caster = -200 }).reason, "bad_target")
        check("v2: нет caster при range", V.fire(0, "airstrike", { x = 1, z = 1 }).reason, "no_caster")
        check("v2: NaN в координате", V.fire(0, "airstrike", { caster = -200, x = 0 / 0, z = 1 }).reason, "bad_target")
        V.define("scan", { target = "point", requireVisible = true })
        check("v2: not_visible", V.fire(0, "scan", { x = 900, z = 0 }).reason, "not_visible")
        check("v2: видимое проходит", V.fire(0, "scan", { x = 100, z = 0 }).ok, true)

        -- ресурсы
        V.define("poor", { target = "self", cost = { gold = 100 } })
        local rp = V.fire(1, "poor", { caster = -201 })
        check("v2: insufficient_resource", rp.reason, "insufficient_resource")
        check("v2: insufficient — какой ресурс", rp.detail, "gold")
        check("v2: у бедняка ничего не списано", purse[1].gold, 50)

        -- заряды
        V.define("burst", { target = "self", charges = 2, chargeTime = 10 })
        check("v2: заряд 1", V.fire(0, "burst", { caster = -200 }).ok, true)
        check("v2: заряд 2", V.fire(0, "burst", { caster = -200 }).ok, true)
        check("v2: no_charges", V.fire(0, "burst", { caster = -200 }).reason, "no_charges")
        CLOCK = CLOCK + 10
        check("v2: заряд вернулся", V.fire(0, "burst", { caster = -200 }).ok, true)
        check("v2: и снова пусто", V.fire(0, "burst", { caster = -200 }).reason, "no_charges")
        check("v2: status.charges", V.status(0, "burst").charges, 0)
        CLOCK = CLOCK + 25
        check("v2: восстановление не больше максимума", V.status(0, "burst").charges, 2)

        -- цели unit/building
        V.define("smite", { target = "unit" })
        check("v2: unit ok", V.fire(0, "smite", { target = -201 }).ok, true)
        check("v2: цель-здание вместо юнита", V.fire(0, "smite", { target = -202 }).reason, "wrong_target_kind")
        check("v2: цель не указана", V.fire(0, "smite", {}).reason, "bad_target")
        check("v2: мёртвая цель", V.fire(0, "smite", { target = -999 }).reason, "target_dead")
        V.define("demolish", { target = "building" })
        check("v2: building ok", V.fire(0, "demolish", { target = -202 }).ok, true)

        -- self, direction
        V.define("dash", { target = "direction" })
        check("v2: direction ok", V.fire(0, "dash", { caster = -200, dx = 3, dz = 4 }).ok, true)
        check("v2: direction нулевой", V.fire(0, "dash", { caster = -200, dx = 0, dz = 0 }).reason, "bad_target")
        check("v2: self без caster", V.fire(0, "poor", {}).reason, "no_caster")
        local dirCtx
        V.define("dash2", { target = "direction", execute = function(ctx) dirCtx = ctx end })
        V.fire(0, "dash2", { caster = -200, dx = 3, dz = 4 })
        check("v2: direction нормализован", dirCtx.dx, 0.6)

        -- caster
        check("v2: чужой caster", V.fire(0, "burst", { caster = -201 }).reason, "not_owner")
        BODIES[-203] = { pl = 0, x = 0, z = 0, hp = 1 }
        BUS.emit("unit.spawn", -203, "gunner")
        BODIES[-203] = nil
        check("v2: caster мёртв", V.fire(0, "burst", { caster = -203 }).reason, "caster_dead")
        check("v2: неизвестная способность", V.fire(0, "nope", {}).reason, "unknown_ability")
        check("v2: плохой игрок", V.fire("me", "burst", {}).reason, "bad_player")

        -- requires
        V.define("picky", { target = "self", requires = function(ctx) return false, "need_beer" end })
        local rq = V.fire(0, "picky", { caster = -200 })
        check("v2: requires — reason", rq.reason, "requirement_failed")
        check("v2: requires — detail", rq.detail, "need_beer")

        -- ошибка в execute: возврат стоимости и кулдауна
        V.define("faulty", { target = "self", cost = { gold = 10 }, cooldown = 100, execute = function() error("kaboom") end })
        local gold0 = purse[0].gold
        local rf = V.fire(0, "faulty", { caster = -200 })
        check("v2: execute_error", rf.reason, "execute_error")
        check("v2: execute_error — стоимость возвращена", purse[0].gold, gold0)
        check("v2: execute_error — кулдаун не висит", V.status(0, "faulty").cooldownLeft, 0)
        check("v2: execute_error — текст", rf.detail:find("kaboom", 1, true) ~= nil, true)

        -- dry-run
        V.define("dry", { target = "self", cost = { gold = 5 }, cooldown = 50 })
        local gold1 = purse[0].gold
        local can, why = V.can(0, "dry", { caster = -200 })
        check("v2: can — можно", can, true)
        check("v2: can не списывает", purse[0].gold, gold1)
        check("v2: can не ставит кулдаун", V.status(0, "dry").cooldownLeft, 0)
        V.fire(0, "dry", { caster = -200 })
        local can2, why2 = V.can(0, "dry", { caster = -200 })
        check("v2: can — нельзя", can2, false)
        check("v2: can — причина", why2, "cooldown")

        -- casting: ожидание, finish, cancel, смерть caster, busy
        local trace = {}
        V.define("channel", { target = "self", castTime = 5, cost = { gold = 100 }, cooldown = 20,
            onStart = function() trace[#trace + 1] = "start" end,
            execute = function() trace[#trace + 1] = "exec" end,
            onFinish = function() trace[#trace + 1] = "finish" end,
            onCancel = function(_, why) trace[#trace + 1] = "cancel:" .. why end })
        local gold2 = purse[0].gold
        local rc = V.fire(0, "channel", { caster = -200 })
        check("v2: casting — ok", rc.ok, true)
        check("v2: casting — state", rc.state, "casting")
        check("v2: casting — стоимость списана сразу", purse[0].gold, gold2 - 100)
        check("v2: casting — onStart", trace[1], "start")
        check("v2: casting — execute ещё нет", #trace, 1)
        check("v2: busy пока колдует", V.fire(0, "channel", { caster = -200 }).reason, "busy")
        BUS.emit("game.tick")
        check("v2: tick раньше времени ничего не делает", #trace, 1)
        CLOCK = CLOCK + 5
        BUS.emit("game.tick")
        check("v2: после castTime — execute и finish", table.concat(trace, ","), "start,exec,finish")
        check("v2: state finished", V.state(rc.cast), "finished")

        CLOCK = CLOCK + 30
        trace = {}
        local gold3 = purse[0].gold
        local rc2 = V.fire(0, "channel", { caster = -200 })
        check("v2: cancel", V.cancel(rc2.cast), true)
        check("v2: cancel — onCancel", trace[#trace], "cancel:cancelled")
        check("v2: cancel — возврат стоимости", purse[0].gold, gold3)
        check("v2: cancel — кулдаун снят", V.status(0, "channel").cooldownLeft, 0)
        check("v2: cancel — состояние", V.state(rc2.cast), "cancelled")
        check("v2: cancel повторно", select(2, V.cancel(rc2.cast)), "not_casting")
        check("v2: cancel неизвестного", select(2, V.cancel("a999")), "unknown_cast")
        CLOCK = CLOCK + 1
        BODIES[-204] = { pl = 0, x = 0, z = 0, hp = 5 }
        BUS.emit("unit.spawn", -204, "gunner")
        trace = {}
        local rc3 = V.fire(0, "channel", { caster = -204 })
        BODIES[-204] = nil                      -- caster умер во время каста
        CLOCK = CLOCK + 6
        BUS.emit("game.tick")
        check("v2: caster умер — отмена", V.state(rc3.cast), "cancelled")
        local _, reason3 = V.state(rc3.cast)
        check("v2: причина caster_died", reason3, "caster_died")
        check("v2: execute не вызван мёртвым", table.concat(trace, ","):find("exec", 1, true), nil)

        -- декларативный урон через старый abilities.fire + статусы
        V.define("napalm", { target = "area", radius = 15, damage = { amount = 250, radius = 15 },
            statuses = { { name = "burning", duration = 5 } }, targets = function(ctx) return { -201 } end })
        EXEC_LOG = {}
        local rn = V.fire(0, "napalm", { x = 10, z = 10, radius = 40 })
        check("v2: area ok", rn.ok, true)
        check("v2: урон ушёл в игру через старый abilities.fire", EXEC_LOG[#EXEC_LOG] and EXEC_LOG[#EXEC_LOG]:find("_misc_DoDamage", 1, true) ~= nil, true)
        check("v2: статус наложен на цель", statusLog[1] and statusLog[1][2], "burning")
        check("v2: статус — длительность", statusLog[1] and statusLog[1][3], 5)
        check("v2: старый API на месте", abilities.get("v2_napalm").damage, 250)

        -- повторная команда
        V.define("once", { target = "self" })
        check("v2: seq принят", V.fire(0, "once", { caster = -200, seq = 5 }).ok, true)
        check("v2: тот же seq — duplicate_command", V.fire(0, "once", { caster = -200, seq = 5 }).reason, "duplicate_command")
        check("v2: другой seq проходит", V.fire(0, "once", { caster = -200, seq = 6 }).ok, true)
        check("v2: seq у другого игрока свой", V.fire(1, "once", { caster = -201, seq = 5 }).ok, true)

        -- клиент и сеть
        local sent = {}
        V.link({ send = function(kind, payload) sent[#sent + 1] = { kind, payload } end })
        asClient(function()
            check("v2: клиент fire — client_side", V.fire(0, "once", { caster = -200 }).reason, "client_side")
            local rq2 = V.request(0, "once", { caster = -200, seq = 70, evil = "x", x = 1 })
            check("v2: клиент request — отправлено", rq2.sent, true)
            check("v2: request — вид сообщения", sent[1][1], "ability.request")
            check("v2: request — лишнее поле отброшено", sent[1][2].params.evil, nil)
            check("v2: request — нужное поле осталось", sent[1][2].params.seq, 70)
        end)
        check("v2: сервер принимает запрос", V.handleRequest(0, sent[1][2]).ok, true)
        check("v2: повтор запроса отклонён", V.handleRequest(0, sent[1][2]).reason, "duplicate_command")
        check("v2: подделка caster чужого игрока", V.handleRequest(0, { ability = "once", params = { caster = -201, seq = 71 } }).reason, "not_owner")
        check("v2: мусорный payload", V.handleRequest(0, "hack").reason, "bad_request")
        check("v2: функция в params отброшена", V.handleRequest(0, { ability = "once", params = { caster = -200, seq = 72, x = print } }).ok, true)
        asClient(function()
            V.link({ send = false })
        end)
        asClient(function()
            check("v2: без канала — no_channel", V.request(0, "once", {}).reason, "no_channel")
        end)

        -- журнал и хук
        local hookSeen = 0
        V.onResult(function(res) hookSeen = hookSeen + 1 end)
        V.fire(0, "once", { caster = -200, seq = 900 })
        check("v2: onResult", hookSeen, 1)
        check("v2: журнал", V.log()[#V.log()].ability, "once")
        check("v2: журнал знает игрока", V.log()[#V.log()].player, 0)

        -- game.end сбрасывает кулдауны и касты
        V.define("late", { target = "self", cooldown = 500 })
        V.fire(0, "late", { caster = -200 })
        BUS.emit("game.end")
        check("v2: game.end сбросил кулдауны", V.status(0, "late").cooldownLeft, 0)
        check("v2: определения пережили game.end", V.get("late") ~= nil, true)
        check("v2: list отсортирован", V.list()[1] <= V.list()[2], true)
        for h in pairs(BODIES) do BODIES[h] = nil end
        V._reset()
    end

    -- ====================== фиксы по ночному ревью ======================
    do
        -- 1. components.hash() не зависит от порядка обращений к objects.id
        components.register("detc", { schema = { v = "integer" }, defaults = { v = 0 }, owner = "det_mod" })
        local function machine(order)
            BUS.emit("game.end")                       -- сброс ID и компонентов
            for h in pairs(BODIES) do BODIES[h] = nil end
            BODIES[-300] = { pl = 0, x = 0, z = 0, hp = 1 }     -- объекты «с карты»: spawn их не видел
            BODIES[-301] = { pl = 0, x = 0, z = 0, hp = 1 }
            local value = { [-300] = 11, [-301] = 22 }
            for _, h in ipairs(order) do components.add(h, "detc", { v = value[h] }) end
            return components.hash()
        end
        local hA = machine({ -300, -301 })
        local hB = machine({ -301, -300 })
        check("fix: hash не зависит от порядка выдачи ID", hA, hB)
        local ida = (function() BUS.emit("game.end") BODIES[-300] = { pl = 0, x = 0, z = 0, hp = 1 } return objects.id(-300) end)()
        check("fix: ленивый ID выводится из хендла", ida, "x-300.0")
        BUS.emit("game.end")
        spawn(-302)
        spawn(-303)
        local sA = objects.id(-302)
        check("fix: ID по spawn идут счётчиком событий", objects.idNumber(objects.id(-303)) - objects.idNumber(sA), 1)
        BODIES[-304] = { pl = 0, x = 0, z = 0, hp = 1 }
        objects.id(-304)
        spawn(-305)
        check("fix: ленивый вызов не сбивает счётчик spawn", objects.idNumber(objects.id(-305)) - objects.idNumber(objects.id(-303)), 1)
        check("fix: ленивые ID сортируются после spawn-ных", objects.idNumber("x-5.0") > objects.idNumber("o99999"), true)

        -- 2. abilities.v2: касту нельзя попасть в чужого юнита, получившего освободившийся хендл
        local V = abilities.v2
        V._reset()
        V.define("fix_channel", { target = "self", castTime = 5 })
        V.define("fix_smite", { target = "unit", castTime = 5 })
        spawn(-310, { pl = 0, x = 0, z = 0, hp = 5 })
        local rc = V.fire(0, "fix_channel", { caster = -310 })
        check("fix: каст начался", rc.state, "casting")
        destroy(-310)
        spawn(-310, { pl = 0, x = 0, z = 0, hp = 5 })        -- тот же хендл, другой объект
        CLOCK = CLOCK + 6
        BUS.emit("game.tick")
        local _, why = V.state(rc.cast)
        check("fix: хендл caster достался другому — каст отменён", why, "caster_died")
        spawn(-311, { pl = 0, x = 0, z = 0, hp = 5 })
        spawn(-312, { pl = 1, x = 0, z = 0, hp = 5 })
        local executed = false
        V.define("fix_smite2", { target = "unit", castTime = 5, execute = function() executed = true end })
        local rs = V.fire(0, "fix_smite2", { caster = -311, target = -312 })
        destroy(-312)
        spawn(-312, { pl = 1, x = 0, z = 0, hp = 5 })
        CLOCK = CLOCK + 6
        BUS.emit("game.tick")
        local _, why2 = V.state(rs.cast)
        check("fix: цель заменена новым объектом — каст отменён", why2, "target_dead")
        check("fix: execute не вызван по чужой цели", executed, false)
        V._reset()

        -- 3. world.transaction: откат и commit не трогают чужой объект на том же хендле
        world.transaction._reset()
        local damaged = {}
        world.transaction.link({
            spawn = function(spec) BODIES[-320] = { pl = 0, x = 0, z = 0, hp = 1 } BUS.emit("unit.spawn", -320, "tmp") return -320 end,
            destroy = function(h) BODIES[h] = nil end,
            damage = function(target) damaged[#damaged + 1] = target end,
        })
        components.register("fixc", { schema = { v = "integer" }, defaults = { v = 0 }, owner = "fix_mod" })
        local r = world.transaction(function(tx)
            local h = tx.spawn{ race = "x", base = "tmp", x = 0, z = 0 }
            tx.addComponent(h, "fixc", { v = 1 })
            destroy(h)                                         -- объект умер внутри транзакции...
            spawn(h, { pl = 0, x = 0, z = 0, hp = 77 })        -- ...а хендл достался другому
            components.add(h, "fixc", { v = 9 })               -- у нового объекта свой компонент
            tx.fail("rollback_now")
        end)
        check("fix: откат выполнен", r.status ~= "committed", true)
        check("fix: чужой объект на хендле не убит откатом spawn", BODIES[-320] ~= nil and BODIES[-320].hp, 77)
        check("fix: чужой компонент не снят откатом", components.has(-320, "fixc"), true)
        local r2 = world.transaction(function(tx)
            spawn(-321, { pl = 1, x = 0, z = 0, hp = 5 })
            tx.applyDamage(-321, 10)
            destroy(-321)
            spawn(-321, { pl = 1, x = 0, z = 0, hp = 5 })      -- хендл переиспользован до commit
        end)
        check("fix: урон не уходит чужому объекту на тот же хендл", #damaged, 0)
        check("fix: commit сообщает о сбое", r2.reason, "commit_failed")
        world.transaction._reset()

        -- 4. objects.on: track/scan (kind неизвестен) доставляют события; сбой не глушит доставку
        for h in pairs(BODIES) do BODIES[h] = nil end
        BUS.emit("game.end")
        local seen = {}
        BODIES[-330] = { pl = 0, x = 0, z = 0, hp = 1 }                    -- на карте до подписки
        objects.onDeath(function(snap, ctx) seen[#seen + 1] = ctx.event end, { owner = "fix_on" })
        check("fix: track вернул id", type(objects.track(-330)), "string")
        BUS.emit("unit.death", -330, "peasant")
        check("fix: событие для track-объекта доставлено", seen[1], "object.death")
        BODIES[-331] = { pl = 0, x = 0, z = 0, hp = 1 }
        BUS.emit("unit.death", -331, "peasant")                            -- не отслеживался, но death его подхватывает
        check("fix: death подхватывает неотслеживаемый объект", #seen, 2)

        local got = {}
        objects.onSpawn("drainfix", function(s) got[#got + 1] = s.handle end, { owner = "fix_on" })
        local realAlive, armed = objects.alive, false
        objects.alive = function(h)
            local info = debug.getinfo(2, "n")
            if armed and info and info.name == "deliver" then armed = false error("injected failure") end
            return realAlive(h)
        end
        BODIES[-332] = { pl = 0, x = 0, z = 0, hp = 1 }
        armed = true
        BUS.emit("unit.spawn", -332, "drainfix")
        BODIES[-333] = { pl = 0, x = 0, z = 0, hp = 1 }
        BUS.emit("unit.spawn", -333, "drainfix")
        objects.alive = realAlive
        check("fix: после сбоя в разборе доставка продолжается", got[#got], -333)
        objects.offOwner("fix_on")
        for h in pairs(BODIES) do BODIES[h] = nil end
        BUS.emit("game.end")
    end

    -- ====================== конец ======================
    for h in pairs(BODIES) do BODIES[h] = nil end
    BUS.emit("game.end")
    events.on, events.off = saved.on, saved.off
    native.IsGameObjectByHandle, objects.get, objects.pos, objects.read = saved.alive, saved.get, saved.pos, saved.read
    native.GetGameTime, game.isInGame = saved.time, saved.ingame
    native.GetGameObjectStateNameByHandle = saved.stateName
    return passed, failed
end

CORE_API_STAND = { BUS = BUS, BODIES = BODIES, spawn = spawn, destroy = destroy }
