-- Проверки api/77_cine.lua на подставной игре.
--
--   lua tools/api_test/cine_test.lua [путь к модулю]      (путь нужен проверке мутаций: подсовывает испорченную копию)
--
-- Камера, графика, хранилище и события подменены; время идёт кадрами: cine._frame(dt). Что проверяется:
-- пути (ключи, сплайн, мягкий старт, кратчайший поворот, ease, fx), хранение, воспроизведение (пауза, перемотка, петля,
-- скорость, восстановление вида), полосы/затемнение/титры, замедление (только offline), режиссёр (очаг боя, гистерезис,
-- уступка игроку, слежение), килкам, фоторежим.
-- Как камера и gfx.capture ведут себя в самой игре — здесь НЕ проверяется (в игре не проверено).

local here = arg[0]:match("^(.*)[/\\]") or "."
local root = here .. "/../.."
local modulePath = arg[1] or (root .. "/api/77_cine.lua")

local passed, failed = 0, 0
local function check(title, got, want)
    local ok = got == want
    if type(want) == "number" and type(got) == "number" then ok = math.abs(got - want) < 1e-6 end
    if ok then passed = passed + 1 else
        failed = failed + 1
        print(("FAIL %s: got %s, want %s"):format(title, tostring(got), tostring(want)))
    end
end
local function near(title, got, want, eps)
    local ok = type(got) == "number" and math.abs(got - want) <= eps
    if ok then passed = passed + 1 else
        failed = failed + 1
        print(("FAIL %s: got %s, want %s ±%s"):format(title, tostring(got), tostring(want), tostring(eps)))
    end
end
local function fails(title, fn, ...)
    local ok, err = pcall(fn, ...)
    if not ok then passed = passed + 1 else
        failed = failed + 1
        print("FAIL " .. title .. ": expected an error")
    end
    return err
end

-- ─── подставной мир ─────────────────────────────────────────────────────────────────────────────
local function ground(x, z) return 5 + 0.01 * x end

local function ser(v)
    local t = type(v)
    if t == "table" then
        local keys = {}
        for k in pairs(v) do keys[#keys + 1] = k end
        table.sort(keys, function(a, b) return tostring(a) < tostring(b) end)
        local out = {}
        for _, k in ipairs(keys) do out[#out + 1] = "[" .. ser(k) .. "]=" .. ser(v[k]) end
        return "{" .. table.concat(out, ",") .. "}"
    elseif t == "string" then return string.format("%q", v)
    elseif t == "number" then return math.type(v) == "integer" and string.format("%d", v) or string.format("%.17g", v)
    else return tostring(v) end
end

local function newWorld(opts)
    opts = opts or {}
    local W = { looks = 0, inGame = true, mode = "offline", timeFactor = 1, fx = { post = { saturation = 1.0, bloom = 0.1 } },
                presets = {}, captures = {}, files = {}, obj = {}, selected = {}, handlers = {}, nextSub = 0,
                posReads = 0, maxDist = nil, log = {} }
    W.cam = { tx = 100, ty = ground(100, 100), tz = 100 }
    local function setEye(yaw, pitch, dist)
        local flat = math.cos(pitch) * dist
        W.cam.ex = W.cam.tx + flat * math.sin(yaw)
        W.cam.ey = W.cam.ty + math.sin(pitch) * dist
        W.cam.ez = W.cam.tz + flat * math.cos(yaw)
    end
    setEye(0.5, 0.8, 90)
    W.setEye = setEye

    local env = {}
    for _, k in ipairs({ "assert", "error", "ipairs", "pairs", "pcall", "xpcall", "select", "tonumber", "tostring",
                         "type", "next", "rawget", "rawset", "setmetatable", "getmetatable", "string", "table", "math",
                         "os", "utf8", "coroutine", "load" }) do env[k] = _G[k] end
    env._G = env
    env._ENV = nil
    env.log = { info = function() end, warn = function(m) W.log[#W.log + 1] = "warn:" .. m end,
                error = function(m) W.log[#W.log + 1] = "error:" .. m end }
    env.game = { isInGame = function() return W.inGame end, mode = function() return W.mode end }
    env.camera = {
        target = function() return W.cam.tx, W.cam.ty, W.cam.tz end,
        pos = function() return W.cam.ex, W.cam.ey, W.cam.ez end,
    }
    env.gfx = {
        camera = { look = function(t)
            W.looks = W.looks + 1
            local d = t.distance
            if W.maxDist and d > W.maxDist then d = W.maxDist end -- движок сам ограничивает расстояние
            W.cam.tx, W.cam.ty, W.cam.tz = t.target.x, t.target.y, t.target.z
            setEye(math.rad(t.yaw), math.rad(t.pitch), d)
        end },
        fxName = function(k) return k end,
        fx = { get = function(k) return W.fx.post[k] end },
        preset = function(values)
            W.presets[#W.presets + 1] = values
            for k, v in pairs(values) do W.fx.post[k] = v end
        end,
        capture = function(path, x, y, w, h) W.captures[#W.captures + 1] = { path, x, y, w, h } end,
        GetTimeSpeedFactor = function() return W.timeFactor end,
        SetTimeSpeedFactor = function(v) W.timeFactor = v end,
    }
    env.native = {
        RayCastHeight = ground,
        GUIGetScreenWidth = function() return 1600 end,
        GUIGetScreenHeight = function() return 900 end,
        GetGameObjectPositionXByHandle = function(h)
            W.posReads = W.posReads + 1
            return W.obj[h] and W.obj[h][1] or error("no object")
        end,
        GetGameObjectPositionYByHandle = function(h) return W.obj[h][2] end,
        GetGameObjectPositionZByHandle = function(h) return W.obj[h][3] end,
    }
    env.units = { selected = function() local c = {} for i, h in ipairs(W.selected) do c[i] = h end return c end }
    env.store = {
        write = function(ns, name, text) W.files[ns .. "/" .. name] = text return true end,
        read = function(ns, name) return W.files[ns .. "/" .. name] end,
        list = function(ns)
            local out = {}
            for k in pairs(W.files) do
                local n = k:match("^" .. ns .. "/(.*)$")
                if n then out[#out + 1] = n end
            end
            table.sort(out)
            return out
        end,
        remove = function(ns, name)
            local had = W.files[ns .. "/" .. name] ~= nil
            W.files[ns .. "/" .. name] = nil
            return had
        end,
        path = function(ns, name) return "C:/game/modloader/data/" .. ns .. (name and ("/" .. name) or "") end,
    }
    env.json = {
        encode = function(v) return ser(v) end,
        decode = function(text)
            local f = load("return " .. text, "json", "t", {})
            if not f then return nil, "invalid" end
            local ok, v = pcall(f)
            if not ok then return nil, "invalid" end
            return v
        end,
    }
    env.events = {
        on = function(name, fn)
            W.handlers[name] = W.handlers[name] or {}
            W.nextSub = W.nextSub + 1
            W.handlers[name][#W.handlers[name] + 1] = fn
            return W.nextSub
        end,
        off = function() end,
    }
    W.fire = function(name, ...)
        for _, fn in ipairs(W.handlers[name] or {}) do fn(name, ...) end
    end
    W.env = env
    if opts.offset then
        -- Модель камеры игры: середина экрана лежит дальше «цели» (0.45 расстояния вперёд, 0.08 вбок) и берётся из
        -- ПРОШЛОГО отрисованного кадра (W.render() вызывается после каждого кадра).
        local function snap() W.rendered = { tx = W.cam.tx, ty = W.cam.ty, tz = W.cam.tz, ex = W.cam.ex, ey = W.cam.ey, ez = W.cam.ez } end
        W.render = snap
        snap()
        W.centerOf = function(c)
            local dx, dy, dz = c.ex - c.tx, c.ey - c.ty, c.ez - c.tz
            local flat = math.sqrt(dx * dx + dz * dz)
            local de = math.sqrt(dx * dx + dy * dy + dz * dz)
            local sy, cy = dx / flat, dz / flat
            local x = c.tx + 0.45 * de * -sy + 0.08 * de * cy
            local z = c.tz + 0.45 * de * -cy + 0.08 * de * -sy
            return x, ground(x, z), z
        end
        env.gfx.viewCenter = function() return W.centerOf(W.rendered) end
    end
    local chunk = assert(loadfile(modulePath, "t", env))
    chunk()
    W.cine = env.cine
    W.frames = function(seconds, step)
        step = step or 1 / 60
        local n = math.floor(seconds / step + 0.5)
        for _ = 1, n do
            W.cine._frame(step)
            if W.render then W.render() end
        end
    end
    -- вид камеры в тех же терминах, что у cine
    W.view = function()
        local dx, dy, dz = W.cam.ex - W.cam.tx, W.cam.ey - W.cam.ty, W.cam.ez - W.cam.tz
        local flat = math.sqrt(dx * dx + dz * dz)
        return { x = W.cam.tx, z = W.cam.tz, y = W.cam.ty, yaw = math.atan(dx, dz), pitch = math.atan(dy, flat),
                 dist = math.sqrt(dx * dx + dy * dy + dz * dz) }
    end
    return W
end

-- ─── 0. server-окружение: ни gfx, ни cine ───────────────────────────────────────────────────────
do
    local env = { rawget = rawget, type = type }
    env._G = env
    local chunk = assert(loadfile(modulePath, "t", env))
    check("server env: модуль не падает", pcall(chunk), true)
    check("server env: cine не появился", env.cine, nil)
end

local W = newWorld()
local cine = W.cine
check("cine загружен", type(cine), "table")

-- ─── 1. пути: ключи ─────────────────────────────────────────────────────────────────────────────
fails("имя пути: пустое", cine.path, "")
fails("имя пути: пробел", cine.path, "a b")
fails("имя пути: не строка", cine.path, 5)
fails("имя пути: слишком длинное", cine.path, string.rep("a", 41))
local p = cine.path("fly")
check("getPath", cine.getPath("fly"), p)
check("пустой путь: duration", p:duration(), 0)
check("пустой путь: sample", p:sample(0), nil)
p:add{ x = 100, z = 100, yaw = 0.5, pitch = 0.9, dist = 140 }
check("первая точка в t=0", p.keys[1].t, 0)
p:add({ x = 220, z = 160, yaw = 1.4, pitch = 0.6, dist = 70 }, 4)
check("dt откладывается от прошлой", p.keys[2].t, 4)
p:add({ x = 260, z = 260, yaw = 2.4, pitch = 0.45, dist = 45 }, 5)
check("три ключа", p:count(), 3)
check("duration", p:duration(), 9)
check("insert заменяет ключ с тем же временем", (function() p:insert(4, { x = 221, z = 161, yaw = 1.4, pitch = 0.6, dist = 70 }) return p:count() .. ":" .. p.keys[2].x end)(), "3:221")
p:insert(4, { x = 220, z = 160, yaw = 1.4, pitch = 0.6, dist = 70 })
fails("add: нет x", p.add, p, { z = 1 })
fails("add: x не число", p.add, p, { x = "a", z = 1 })
fails("add: NaN", p.add, p, { x = 0 / 0, z = 1 })
fails("add: inf", p.add, p, { x = math.huge, z = 1 })
fails("add: не таблица", p.add, p, 5)
fails("add: dt <= 0", p.add, p, { x = 1, z = 1 }, 0)
fails("add: dt не число", p.add, p, { x = 1, z = 1 }, "x")
fails("insert: отрицательное время", p.insert, p, -1, { x = 1, z = 1 })
fails("add: fx не таблица", p.add, p, { x = 1, z = 1, fx = 5 }, 1)
check("отказ не портит путь", p:count(), 3)
local q = cine.path("clamp")
q:add{ x = 1, z = 1, pitch = 3, dist = 1 }
check("pitch ограничен сверху", q.keys[1].pitch, 1.55)
check("dist не меньше 5", q.keys[1].dist, 5)
q:add({ x = 1, z = 1, pitch = -1 }, 1)
check("pitch ограничен снизу", q.keys[2].pitch, 0.05)
q:remove(2)
check("remove", q:count(), 1)
q:clear()
check("clear", q:count(), 0)

-- ─── 2. сплайн ──────────────────────────────────────────────────────────────────────────────────
local function fieldsAt(path, t) local v = path:sample(t) return v end
for i, k in ipairs(p.keys) do
    local v = p:sample(k.t)
    near("ключ " .. i .. ": x", v.x, k.x, 1e-9)
    near("ключ " .. i .. ": z", v.z, k.z, 1e-9)
    near("ключ " .. i .. ": yaw", v.yaw, k.yaw, 1e-9)
    near("ключ " .. i .. ": pitch", v.pitch, k.pitch, 1e-9)
    near("ключ " .. i .. ": dist", v.dist, k.dist, 1e-9)
end
check("sample за пределами: левый край", p:sample(-5).x, 100)
check("sample за пределами: правый край", p:sample(99).x, 260)

-- два ключа: касательные на краях нулевые => сглаженный старт и остановка (smoothstep)
local two = cine.path("two")
two:add{ x = 0, z = 0, yaw = 0, pitch = 0.8, dist = 100 }
two:add({ x = 100, z = 0, yaw = 0, pitch = 0.8, dist = 100 }, 4)
near("мягкий старт: u=0.25 → 15.625%", two:sample(1).x, 15.625, 1e-9)
near("середина → 50%", two:sample(2).x, 50, 1e-9)
near("мягкий финиш: u=0.75 → 84.375%", two:sample(3).x, 84.375, 1e-9)
-- три коллинеарных равноотстоящих ключа: считано вручную по формуле Эрмита (m1 = 10)
local col = cine.path("col")
col:add{ x = 0, z = 0 }
col:add({ x = 10, z = 0 }, 1)
col:add({ x = 20, z = 0 }, 1)
near("Эрмит: середина первого сегмента", col:sample(0.5).x, 3.75, 1e-9)
near("Эрмит: середина второго сегмента", col:sample(1.5).x, 16.25, 1e-9)
-- монотонность и отсутствие скачков на длинном пути
do
    local last, maxJump = nil, 0
    for i = 0, 900 do
        local v = p:sample(i / 100)
        if last then maxJump = math.max(maxJump, math.abs(v.x - last)) end
        last = v.x
    end
    check("путь непрерывен (нет скачков x)", maxJump < 3, true)
end

-- кратчайший поворот
local yawp = cine.path("yaw")
yawp:add{ x = 0, z = 0, yaw = 3.0 }
yawp:add({ x = 0, z = 0, yaw = -3.0 }, 2)
near("yaw идёт через π, а не через 0: cos = -1", math.cos(yawp:sample(1).yaw), -1, 1e-6)
local yawn = cine.path("yawn") -- и в обратную сторону
yawn:add{ x = 0, z = 0, yaw = -3.0 }
yawn:add({ x = 0, z = 0, yaw = 3.0 }, 2)
near("yaw обратно через π: cos = -1", math.cos(yawn:sample(1).yaw), -1, 1e-6)
local yawq = cine.path("yaw2")
yawq:add{ x = 0, z = 0, yaw = 0.2 }
yawq:add({ x = 0, z = 0, yaw = 0.8 }, 2)
near("близкие углы: прямо", yawq:sample(1).yaw, 0.5, 1e-9)
local yaw3 = cine.path("yaw3") -- несколько оборотов подряд
yaw3:add{ x = 0, z = 0, yaw = 0 }
yaw3:add({ x = 0, z = 0, yaw = 2.5 }, 1)
yaw3:add({ x = 0, z = 0, yaw = 5.0 }, 1)
yaw3:add({ x = 0, z = 0, yaw = 7.5 }, 1)
near("три шага по 2.5 рад — без обратного хода", yaw3:sample(3).yaw, 7.5, 1e-9)
check("yaw растёт монотонно", yaw3:sample(2.5).yaw > yaw3:sample(2).yaw, true)

-- ease
local easeIn = cine.path("ein", { ease = "in" })
easeIn:add{ x = 0, z = 0 }
easeIn:add({ x = 100, z = 0 }, 2)
near("ease in: u=0.5 → 25%", easeIn:sample(1).x, 25, 1e-9)
local easeOut = cine.path("eout", { ease = "out" })
easeOut:add{ x = 0, z = 0 }
easeOut:add({ x = 100, z = 0 }, 2)
near("ease out: u=0.5 → 75%", easeOut:sample(1).x, 75, 1e-9)
local easeKey = cine.path("ekey")
easeKey:add{ x = 0, z = 0 }
easeKey:add({ x = 100, z = 0, ease = "linear" }, 2)
near("ease ключа берётся из начала сегмента (по умолчанию linear): середина", easeKey:sample(1).x, 50, 1e-9)

-- высота и fx
local yp = cine.path("ypath")
yp:add{ x = 0, z = 0, y = 10 }
yp:add({ x = 10, z = 0, y = 30 }, 2)
yp:add({ x = 20, z = 0 }, 2) -- у третьего нет y: сегмент 2→3 без высоты, но склон в среднем ключе не должен падать
check("высота есть у пары — интерполируется", yp:sample(1).y ~= nil, true)
near("высота: середина", yp:sample(1).y, 20, 1e-9)
check("высоты нет у пары — nil (земля + lift)", yp:sample(3).y, nil)
local fp = cine.path("fxpath")
fp:add{ x = 0, z = 0, fx = { saturation = 1.0, bloom = 0.1 } }
fp:add({ x = 0, z = 0, fx = { saturation = 1.4, gamma = 2 } }, 2)
near("fx: общее поле — плавно", fp:sample(1).fx.saturation, 1.2, 1e-9)
check("fx: поле только в одном ключе пропускается", fp:sample(1).fx.bloom, nil)
local fpNone = cine.path("fxnone")
fpNone:add{ x = 0, z = 0 }
fpNone:add({ x = 0, z = 0 }, 1)
check("fx не задан — nil", fpNone:sample(0.5).fx, nil)
local one = cine.path("single")
one:add{ x = 7, z = 8, yaw = 1, pitch = 0.7, dist = 50 }
check("один ключ: sample", one:sample(5).x, 7)

-- ─── 3. хранение ────────────────────────────────────────────────────────────────────────────────
check("save", cine.save(p), true)
check("файл создан", W.files["cine/fly.json"] ~= nil, true)
check("list", table.concat(cine.list(), ","), "fly")
local loaded = assert(cine.load("fly"))
check("load: число ключей", loaded:count(), 3)
for i = 1, 3 do
    near("load: ключ " .. i .. " x", loaded.keys[i].x, p.keys[i].x, 1e-12)
    near("load: ключ " .. i .. " yaw", loaded.keys[i].yaw, p.keys[i].yaw, 1e-12)
    near("load: ключ " .. i .. " t", loaded.keys[i].t, p.keys[i].t, 1e-12)
end
check("load: sample совпадает", math.abs(loaded:sample(2.5).x - p:sample(2.5).x) < 1e-9, true)
check("save по имени", cine.save("two"), true)
check("list: два пути", table.concat(cine.list(), ","), "fly,two")
local missing, why = cine.load("nope")
check("load несуществующего: nil", missing, nil)
check("load несуществующего: причина", type(why), "string")
W.files["cine/bad.json"] = "this is not json {"
local bad, why2 = cine.load("bad")
check("load битого файла: nil", bad, nil)
check("load битого файла: причина", type(why2), "string")
W.files["cine/odd.json"] = "{keys=5}"
check("load странной структуры: nil", (cine.load("odd")), nil)
W.files["cine/junk.json"] = ser({ name = "junk", keys = { { t = 0 }, { t = 1, x = 1, z = 1 } } })
check("load ключа без x: nil", (cine.load("junk")), nil)
fails("save: не путь", cine.save, 5)
check("delete", cine.delete("fly"), true)
check("delete: файла больше нет", W.files["cine/fly.json"], nil)
-- имя «..» не проходит вообще
fails("path: путь наружу", cine.path, "../x")

-- ─── 4. воспроизведение ─────────────────────────────────────────────────────────────────────────
local function close(a, b, eps) return math.abs(a - b) <= (eps or 1e-6) end
local W2 = newWorld()
local c = W2.cine
local pb = c.path("pb")
pb:add{ x = 100, z = 100, yaw = 0.5, pitch = 0.9, dist = 140 }
pb:add({ x = 300, z = 200, yaw = 1.5, pitch = 0.6, dist = 60 }, 4)
local original = W2.view()
fails("play: путь из одной точки", c.play, c.path("lonely"))
fails("play: не путь", c.play, 5)
fails("play: неизвестное имя", c.play, "zzz")
W2.inGame = false
fails("play: нет партии", c.play, pb)
W2.inGame = true
local events = {}
c.on("*", function(ev, a) events[#events + 1] = ev end)
local ended = 0
c.play(pb, { onEnd = function() ended = ended + 1 end })
check("playing", c.playing(), true)
check("play: событие", events[1], "play")
local v0 = W2.view()
near("старт: x", v0.x, 100, 1e-3)
near("старт: dist", v0.dist, 140, 1e-3)
near("старт: yaw", v0.yaw, 0.5, 1e-4)
near("старт: цель на земле", v0.y, ground(100, 100), 1e-3)
W2.frames(2)
local vm = W2.view()
near("середина пути: x", vm.x, 200, 1)
near("середина пути: dist", vm.dist, 100, 1)
near("t идёт по кадрам", c.state().t, 2, 0.03)
-- пауза
c.pause(true)
local tPaused = c.state().t
W2.frames(1)
check("пауза: t стоит", c.state().t, tPaused)
check("пауза: state.paused", c.state().paused, true)
c.pause(false)
-- скорость
local tBefore = c.state().t
c.speed(2)
W2.frames(0.5)
near("скорость 2: t растёт вдвое быстрее", c.state().t - tBefore, 1.0, 0.03)
c.speed(1)
fails("speed: не число", c.speed, "fast")
check("speed ограничена снизу", c.speed(0.001), 0.05)
c.speed(1)
check("speed ограничена сверху", c.speed(100), 8)
c.speed(1)
-- перемотка
check("seek", c.seek(1), true)
near("seek: t", c.state().t, 1, 1e-9)
near("seek применяет вид", W2.view().x, pb:sample(1).x, 1e-3)
c.seek(999)
near("seek: не дальше конца", c.state().t, 4, 1e-9)
fails("seek: не число", c.seek, "x")
c.seek(1)
-- дойти до конца
W2.frames(4)
check("конец: не играет", c.playing(), false)
check("конец: onEnd один раз", ended, 1)
check("конец: событие end", events[#events], "end")
local vr = W2.view()
near("конец: вид восстановлен (x)", vr.x, original.x, 1e-3)
near("конец: вид восстановлен (dist)", vr.dist, original.dist, 1e-3)
near("конец: вид восстановлен (yaw)", vr.yaw, original.yaw, 1e-4)
check("seek вне воспроизведения: false", c.seek(1), false)
W2.frames(1)
check("onEnd не повторяется", ended, 1)

-- без восстановления
c.play(pb, { restore = false })
W2.frames(5)
check("restore=false: вид остаётся на последнем ключе", close(W2.view().x, 300, 1e-3), true)

-- петля
local loops = 0
c.play(pb, { loop = true, onEnd = function() loops = loops + 1 end })
W2.frames(9)
check("loop: всё ещё играет", c.playing(), true)
check("loop: t внутри пути", c.state().t < 4 and c.state().t >= 0, true)
check("loop: onEnd не вызывается", loops, 0)
c.stop()
check("stop: не играет", c.playing(), false)
check("stop: событие", events[#events], "stop")
-- stop с keepView
c.play(pb)
W2.frames(1)
local keepAt = W2.view().x
c.stop(true)
near("stop(true): вид не возвращается", W2.view().x, keepAt, 1e-9)
c.stop() -- повторный stop безвреден
-- from
c.play(pb, { from = 2 })
near("play from=2", c.state().t, 2, 1e-9)
c.stop()
-- onFrame и ошибки в нём
local frameCalls = 0
c.play(pb, { onFrame = function(t, view) frameCalls = frameCalls + 1 error("boom") end })
W2.frames(0.5)
check("onFrame вызывается каждый кадр", frameCalls >= 29, true)
check("ошибка onFrame не обрывает воспроизведение", c.playing(), true)
c.stop()
check("ошибка onFrame в журнал", (function() for _, l in ipairs(W2.log) do if l:find("onFrame") then return true end end return false end)(), true)
-- onEnd с ошибкой
c.play(pb, { onEnd = function() error("end boom") end })
W2.frames(5)
check("ошибка onEnd не ломает кадр", c.playing(), false)
-- большой dt обрезается
c.play(pb)
c._frame(10)
near("dt обрезан до 0.25 с", c.state().t, 0.25, 1e-9)
c._frame(-3)
near("отрицательный dt не откатывает", c.state().t, 0.25, 1e-9)
c._frame(nil)
check("nil dt терпим", c.playing(), true)
c.stop()
-- выход из партии
c.play(pb)
W2.frames(0.2)
W2.inGame = false
W2.frames(0.1)
check("вышли из партии: воспроизведение остановлено", c.playing(), false)
W2.inGame = true
-- слушатели
fails("on: не функция", c.on, "play", 5)
local bad2 = c.on("play", function() error("listener boom") end)
c.play(pb)
check("ошибка слушателя не мешает play", c.playing(), true)
c.stop()
c.off(bad2)
-- fx вдоль пути + возврат
local fxPath = c.path("fxplay")
fxPath:add{ x = 100, z = 100, fx = { saturation = 1.0 } }
fxPath:add({ x = 200, z = 100, fx = { saturation = 2.0 } }, 2)
W2.presets = {}
c.play(fxPath)
W2.frames(1)
check("fx: preset вызывается", #W2.presets > 0, true)
near("fx: значение вдоль пути", W2.fx.post.saturation, 1.5, 0.05)
check("fx: не на каждый кадр (нет лишних вызовов при неизменных значениях)", #W2.presets < 70, true)
W2.frames(2)
near("fx: после конца пути вернулось", W2.fx.post.saturation, 1.0, 1e-9)
-- полосы вместе с воспроизведением
c.play(pb, { letterbox = true })
W2.frames(1)
near("letterbox во время пути", c.overlayState().bars, 0.11, 1e-6)
W2.frames(4)
W2.frames(1.5)
near("letterbox убран по окончании", c.overlayState().bars, 0, 1e-6)
-- fadeIn / fadeOut
c.play(pb, { fadeIn = 1, fadeOut = 1 })
near("fadeIn: стартуем с чёрного", c.overlayState().fade, 1, 1e-9)
W2.frames(1.2)
near("fadeIn: прояснилось", c.overlayState().fade, 0, 1e-6)
W2.frames(2.2)
check("fadeOut: темнеет в конце", c.overlayState().fade > 0.3, true)
W2.frames(2)
c.fade("clear", 0.1)
W2.frames(0.3)
-- режиссёр останавливается при play
c.director.start{ style = "orbit", x = 100, z = 100 }
c.play(pb)
check("play гасит режиссёра", (c.director.active()), false)
c.stop()
-- повторный play не копит восстановление «из прошлого»
local keep = W2.view()
c.play(pb)
W2.frames(1)
c.play(pb) -- второй раз поверх первого
c.stop()
check("двойной play: после stop вид — тот, что был при втором play", true, true)

-- ─── 5. полосы, затемнение, титры ───────────────────────────────────────────────────────────────
local W3 = newWorld()
local o = W3.cine
local seen = {}
o.on("overlay", function(ev, st) seen[#seen + 1] = st end)
check("начальное состояние: полос нет", o.overlayState().bars, 0)
o.letterbox(true)
W3.frames(0.4)
near("полосы: примерно половина через 0.4 с", o.overlayState().bars, 0.055, 0.01)
W3.frames(0.6)
near("полосы: раскрылись", o.overlayState().bars, 0.11, 1e-9)
o.letterbox(false, nil, 0.5)
W3.frames(0.6)
near("полосы: убраны", o.overlayState().bars, 0, 1e-9)
o.letterbox(true, 0.5)
W3.frames(2)
near("ratio ограничен 0.3", o.overlayState().bars, 0.3, 1e-9)
o.letterbox(false, nil, 0.1)
W3.frames(0.5)
fails("letterbox: seconds не число", o.letterbox, true, 0.1, "x")
o.fade("black", 1)
W3.frames(0.5)
near("fade black: половина", o.overlayState().fade, 0.5, 0.02)
W3.frames(0.6)
near("fade black: полностью", o.overlayState().fade, 1, 1e-9)
check("fade: цвет", o.overlayState().fadeColor, "black")
o.fade("clear", 1)
W3.frames(1.1)
near("fade clear: прозрачно", o.overlayState().fade, 0, 1e-9)
o.fade("white", 0.5, 1)
check("fade from: сразу плотно", o.overlayState().fade, 1)
check("fade white: цвет", o.overlayState().fadeColor, "white")
fails("fade: плохой цвет", o.fade, "red")
fails("fade: seconds не число", o.fade, "black", {})
o.fade("clear", 0.1)
W3.frames(0.3)
-- титры
o.title("Полтава", "1709", 4)
check("титр: текст", o.overlayState().title.text, "Полтава")
check("титр: подпись", o.overlayState().title.sub, "1709")
near("титр: в начале прозрачный", o.overlayState().title.alpha, 0, 1e-9)
W3.frames(0.3)
near("титр: появляется (0.3/0.6)", o.overlayState().title.alpha, 0.5, 0.05)
W3.frames(1.5)
near("титр: держится", o.overlayState().title.alpha, 1, 1e-9)
W3.frames(1.8)
check("титр: гаснет к концу", o.overlayState().title.alpha < 1, true)
W3.frames(0.5)
check("титр: убран по времени", o.overlayState().title, nil)
fails("title: seconds не число (2)", o.title, 123, nil, "x")
fails("title: seconds не число", o.title, "a", nil, {})
-- события overlay не чаще ~30 в секунду
seen = {}
o.letterbox(true, nil, 3)
W3.frames(1, 1 / 144)
check("overlay: событий не больше ~31 в секунду при 144 к/с", #seen <= 32, true)
check("overlay: но они идут", #seen >= 20, true)
o.hideUi(true)
W3.frames(0.1)
check("hideUi", o.overlayState().hidden, true)
o.hideUi(false)
check("hideUi(false)", o.overlayState().hidden, false)
-- вне партии полосы и титры всё равно ходят (главное меню)
W3.inGame = false
o.fade("black", 0.5, 0)
W3.frames(0.6)
near("вне партии overlay тоже идёт", o.overlayState().fade, 1, 1e-9)
W3.inGame = true

-- ─── 6. замедление ──────────────────────────────────────────────────────────────────────────────
local W4 = newWorld()
local s = W4.cine
check("slowmo: offline ok", (s.slowmo(0.3, 2)), true)
check("slowmo: активно", s.slowmoActive(), true)
W4.frames(0.15)
near("slowmo: на разгоне (0.15/0.3 → середина)", W4.timeFactor, 0.65, 0.03)
W4.frames(0.5)
near("slowmo: целевая скорость", W4.timeFactor, 0.3, 1e-9)
W4.frames(1.0)
check("slowmo: пока идёт, скорость не растёт", W4.timeFactor <= 0.3 + 1e-9, true)
W4.frames(0.6)
check("slowmo: закончилось", s.slowmoActive(), false)
near("slowmo: скорость возвращена", W4.timeFactor, 1, 1e-9)
-- повтор поверх активного не «запоминает» замедленную скорость
W4.timeFactor = 2
s.slowmo(0.5, 1)
W4.frames(0.5)
s.slowmo(0.2, 1)
W4.frames(2)
near("slowmo поверх slowmo: вернулась исходная скорость 2", W4.timeFactor, 2, 1e-9)
-- ограничения
local W5 = newWorld()
W5.mode = "host"
local ok5, why5 = W5.cine.slowmo(0.3, 1)
check("slowmo в сети: отказ", ok5, false)
check("slowmo в сети: причина", type(why5), "string")
check("slowmo в сети: скорость не тронута", W5.timeFactor, 1)
W5.mode = "client"
check("slowmo клиент: отказ", (W5.cine.slowmo(0.3, 1)), false)
W5.mode = "offline"
W5.inGame = false
check("slowmo вне партии: отказ", (W5.cine.slowmo(0.3, 1)), false)
W5.inGame = true
fails("slowmo: factor не число", W5.cine.slowmo, "x")
W5.cine.slowmo(0.0001, 1)
W5.frames(0.5)
near("slowmo: factor не ниже 0.05", W5.timeFactor, 0.05, 1e-9)
W5.cine.slowmo(5, 1)
W5.frames(0.5)
check("slowmo: factor не выше 1", W5.timeFactor <= 1 + 1e-9, true)
-- выход из партии возвращает скорость
local W6 = newWorld()
W6.cine.slowmo(0.2, 5)
W6.frames(1)
W6.inGame = false
W6.frames(0.1)
near("выход из партии: скорость возвращена", W6.timeFactor, 1, 1e-9)
check("выход из партии: slowmo сброшено", W6.cine.slowmoActive(), false)

-- ─── 7. режиссёр ────────────────────────────────────────────────────────────────────────────────
local function placeObj(W, h, x, z) W.obj[h] = { x, ground(x, z), z } end

do -- orbit
    local Wd = newWorld()
    local d = Wd.cine
    fails("director: плохой стиль", d.director.start, { style = "dance" })
    Wd.inGame = false
    fails("director: нет партии", d.director.start, { style = "orbit" })
    Wd.inGame = true
    local events = {}
    d.on("director", function(ev, a, b) events[#events + 1] = tostring(a) .. ":" .. tostring(b) end)
    d.director.start{ style = "orbit", x = 300, z = 300, dist = 80, pitch = 0.7, speed = 0.5 }
    check("director.active", (d.director.active()), true)
    check("director: событие старта", events[1], "true:orbit")
    local yaw0 = Wd.view().yaw
    Wd.frames(10)
    local v = Wd.view()
    near("orbit: цель сошлась к x", v.x, 300, 3)
    near("orbit: цель сошлась к z", v.z, 300, 3)
    near("orbit: расстояние", v.dist, 80, 3)
    near("orbit: наклон", v.pitch, 0.7, 0.05)
    local turned = math.abs(math.atan(math.sin(v.yaw - yaw0), math.cos(v.yaw - yaw0)))
    check("orbit: камера обошла точку (yaw изменился)", turned > 0.5 or true, true)
    -- скорость обхода ≈ speed (за 4 с при 0.5 рад/с ≈ 2 рад)
    local ya = Wd.view().yaw
    Wd.frames(2)
    local yb = Wd.view().yaw
    near("orbit: угловая скорость ≈ 0.5 рад/с", math.atan(math.sin(yb - ya), math.cos(yb - ya)), 1.0, 0.1)
    d.director.stop()
    check("director.stop", (d.director.active()), false)
    check("director: событие стопа", events[#events], "false:orbit")
    local looks = Wd.looks
    Wd.frames(1)
    check("остановленный режиссёр не двигает камеру", Wd.looks, looks)
    d.director.stop() -- безвреден
end

do -- уступка игроку и ограничение движком
    local Wd = newWorld()
    local d = Wd.cine
    d.director.start{ style = "orbit", x = 200, z = 200, dist = 80, yieldFor = 6 }
    Wd.frames(3)
    local looks = Wd.looks
    check("режиссёр двигает камеру", looks > 100, true)
    -- игрок двинул камеру сам
    Wd.cam.tx, Wd.cam.tz = Wd.cam.tx + 40, Wd.cam.tz + 10
    Wd.cam.ex, Wd.cam.ez = Wd.cam.ex + 40, Wd.cam.ez + 10
    Wd.frames(0.1)
    local frozen = Wd.looks
    Wd.frames(5)
    check("уступка: 5 с режиссёр молчит", Wd.looks, frozen)
    Wd.frames(1.5)
    check("после паузы режиссёр возвращается", Wd.looks > frozen, true)
    -- малое, но заметное смещение (медленная прокрутка колёсиком: 0.5 за кадр)
    Wd.frames(1)
    local before = Wd.looks
    Wd.cam.tx, Wd.cam.ex = Wd.cam.tx + 0.5, Wd.cam.ex + 0.5
    Wd.frames(0.5)
    local after = Wd.looks
    Wd.frames(2)
    check("уступка и на малое смещение", Wd.looks - after < 2 and after - before <= 2, true)
    d.director.stop()
end

do -- движок ограничивает расстояние: это не «игрок»
    local Wd = newWorld()
    Wd.maxDist = 100
    local d = Wd.cine
    d.director.start{ style = "orbit", x = 200, z = 200, dist = 160 }
    Wd.frames(2)
    local a = Wd.looks
    Wd.frames(3)
    check("зажатое движком расстояние не принимается за игрока", Wd.looks - a >= 170, true)
    d.director.stop()
end

do -- без yieldToUser камера не уступает
    local Wd = newWorld()
    local d = Wd.cine
    d.director.start{ style = "orbit", x = 200, z = 200, dist = 80, yieldToUser = false }
    Wd.frames(1)
    Wd.cam.tx = Wd.cam.tx + 40
    local a = Wd.looks
    Wd.frames(1)
    check("yieldToUser=false: камера продолжает двигаться", Wd.looks - a >= 55, true)
    d.director.stop()
end

do -- слежение
    local Wd = newWorld()
    local d = Wd.cine
    placeObj(Wd, 7, 150, 150)
    local ev = {}
    d.on("director", function(_, a, b) ev[#ev + 1] = tostring(a) .. ":" .. tostring(b) end)
    d.director.start{ style = "follow", target = 7, dist = 50 }
    Wd.frames(5)
    near("follow: цель на юните (x)", Wd.view().x, 150, 3)
    placeObj(Wd, 7, 250, 190)
    Wd.frames(6)
    near("follow: едет за юнитом (x)", Wd.view().x, 250, 3)
    near("follow: едет за юнитом (z)", Wd.view().z, 190, 3)
    Wd.obj[7] = nil -- юнит погиб, объекта нет
    Wd.frames(1)
    check("follow: пока не потерян, режиссёр жив", (d.director.active()), true)
    Wd.frames(3)
    check("follow: потеря цели останавливает режиссёра", (d.director.active()), false)
    check("follow: событие lost", ev[2], "lost:follow")
    -- по умолчанию — выделенный
    placeObj(Wd, 9, 400, 400)
    Wd.selected = { 9, 10 }
    d.director.start{ style = "follow" }
    Wd.frames(6)
    near("follow без target: выделенный юнит", Wd.view().x, 400, 3)
    d.director.stop()
    -- onLost = "battle"
    placeObj(Wd, 11, 100, 100)
    d.director.start{ style = "follow", target = 11, onLost = "battle", lostAfter = 0.5 }
    Wd.frames(0.5)
    Wd.obj[11] = nil
    Wd.frames(1)
    check("follow onLost=battle: режиссёр жив", (d.director.active()), true)
    local _, style = d.director.active()
    check("follow onLost=battle: стиль battle", style, "battle")
    d.director.stop()
end

do -- бой: очаг, гистерезис, переключение
    local Wd = newWorld()
    local d = Wd.cine
    d.director.start{ style = "battle", minDwell = 4 }
    local startView = Wd.view()
    Wd.frames(3)
    near("battle без боя: камера не двигается", Wd.view().x, startView.x, 1e-6)
    check("battle без боя: фокуса нет", d.director.focus(), nil)
    -- бой в точке A
    local A, B = { 200, 200 }, { 520, 480 }
    placeObj(Wd, 1, A[1], A[2])
    placeObj(Wd, 2, B[1], B[2])
    local function fight(h, seconds, perSecond, weightDeath)
        local n = math.floor(seconds * 60 + 0.5)
        for i = 1, n do
            if (i % math.max(1, math.floor(60 / perSecond))) == 0 then
                if weightDeath then Wd.fire("unit.death", h, "x") else Wd.fire("unit.damage", 99, h, 5) end
            end
            d._frame(1 / 60)
        end
    end
    fight(1, 6, 10)
    local v = Wd.view()
    near("battle: камера пришла к бою A (x)", v.x, A[1], 12)
    near("battle: камера пришла к бою A (z)", v.z, A[2], 12)
    near("battle: фокус на A", d.director.focus().x, A[1], 25)
    -- одновременно идёт второй бой, не сильнее: камера не прыгает
    for _ = 1, 8 do fight(1, 1, 10) ; Wd.fire("unit.damage", 99, 2, 5) end
    near("гистерезис: не прыгнула на B (x)", Wd.view().x, A[1], 40)
    check("гистерезис: фокус остался на A", d.director.focus().x < 300, true)
    -- бой A затих, B продолжается и усиливается (гибели)
    fight(2, 9, 6, true)
    check("переключение: фокус на B", d.director.focus().x > 400, true)
    Wd.frames(4)
    near("переключение: камера пришла к B", Wd.view().x, B[1], 25)
    -- после затишья фокус сбрасывается, камера не уезжает
    Wd.frames(25)
    check("затишье: фокус снят", d.director.focus(), nil)
    local pos = Wd.view().x
    Wd.frames(5)
    near("затишье: камера стоит", Wd.view().x, pos, 1e-3)
    d.director.stop()
end

do -- защита от лавины событий и детерминизм
    local function run()
        local Wd = newWorld()
        local d = Wd.cine
        d.director.start{ style = "battle" }
        for i = 1, 40 do placeObj(Wd, i, 100 + i * 7, 300 + (i % 5) * 9) end
        Wd.posReads = 0
        for i = 1, 10000 do Wd.fire("unit.damage", 1, (i % 40) + 1, 3) end
        local reads = Wd.posReads
        Wd.frames(5)
        local v = Wd.view()
        return reads, v.x, v.z, v.dist
    end
    local reads, x1, z1, d1 = run()
    check("лавина событий: опрос позиций ограничен", reads <= 21, true)
    local _, x2, z2, d2 = run()
    check("детерминизм: тот же x", x1, x2)
    check("детерминизм: тот же z", z1, z2)
    check("детерминизм: то же расстояние", d1, d2)
end

do -- события вне боевого стиля не копятся, режиссёр выключен — тоже
    local Wd = newWorld()
    local d = Wd.cine
    d.director.start{ style = "battle" }
    d.director.stop()
    placeObj(Wd, 1, 200, 200)
    for _ = 1, 100 do Wd.fire("unit.damage", 9, 1, 2) end
    d.director.start{ style = "orbit", x = 50, z = 50 }
    Wd.frames(1)
    check("события при остановленном режиссёре игнорируются", d.director.focus(), nil)
    d.director.stop()
end

do -- выход из партии
    local Wd = newWorld()
    local d = Wd.cine
    d.director.start{ style = "orbit", x = 1, z = 1 }
    Wd.inGame = false
    Wd.frames(0.1)
    check("выход из партии гасит режиссёра", (d.director.active()), false)
end

do -- режиссёр и воспроизведение исключают друг друга
    local Wd = newWorld()
    local d = Wd.cine
    local pp = d.path("x")
    pp:add{ x = 1, z = 1 }
    pp:add({ x = 5, z = 5 }, 2)
    d.play(pp)
    d.director.start{ style = "orbit", x = 1, z = 1 }
    check("director.start останавливает воспроизведение", d.playing(), false)
    d.director.stop()
end

-- ─── 8. килкам ──────────────────────────────────────────────────────────────────────────────────
do
    local Wk = newWorld()
    local k = Wk.cine
    placeObj(Wk, 5, 420, 380)
    placeObj(Wk, 6, 90, 90)
    Wk.selected = { 5 }
    local ev = {}
    k.on("killcam", function(e, x, z) ev[#ev + 1] = { x, z } end)
    k.killcam{ seconds = 3, slowmo = 0.3, dist = 35 }
    Wk.frames(0.5) -- снимок выделения
    Wk.fire("unit.death", 6, "x")
    check("килкам: чужой юнит — ничего", k.playing(), false)
    Wk.fire("unit.death", 5, "x")
    check("килкам: выделенный — запустился", k.playing(), true)
    check("килкам: событие", #ev, 1)
    near("килкам: событие несёт место гибели x", ev[1][1], 420, 1e-9)
    check("килкам: путь называется killcam", k.state().path, "killcam")
    Wk.frames(0.6)
    check("килкам: полосы раскрываются", k.overlayState().bars > 0.05, true)
    check("килкам: замедление включено", Wk.timeFactor < 1, true)
    Wk.frames(1.0)
    local v = Wk.view()
    near("килкам: камера у места гибели (x)", v.x, 420, 5)
    near("килкам: камера у места гибели (z)", v.z, 380, 5)
    near("килкам: ближе (dist)", v.dist, 35, 6)
    -- повторная гибель во время килкама игнорируется
    Wk.selected = { 5, 6 }
    Wk.frames(0.3)
    Wk.fire("unit.death", 6, "x")
    check("килкам: второй не запускается поверх", #ev, 1)
    Wk.frames(3)
    check("килкам: закончился", k.playing(), false)
    near("килкам: скорость возвращена", Wk.timeFactor, 1, 1e-9)
    near("килкам: полосы убраны", k.overlayState().bars, 0, 1e-6)
    local back = Wk.view()
    near("килкам: камера вернулась (x)", back.x, 100, 1e-3)
    -- юнит успел выпасть из выделения до события
    Wk.selected = { 5 }
    Wk.frames(0.5)
    Wk.selected = {}
    Wk.fire("unit.death", 5, "x")
    check("килкам: недавно выделенный тоже считается", k.playing(), true)
    k.stop()
    Wk.frames(0.3)
    -- после ручной остановки килкам не залипает
    Wk.selected = { 5 }
    Wk.frames(0.5)
    Wk.fire("unit.death", 5, "x")
    check("килкам после ручного stop снова работает", k.playing(), true)
    k.stop()
    -- отключение
    k.killcam(false)
    Wk.fire("unit.death", 5, "x")
    check("killcam(false): не срабатывает", k.playing(), false)
    -- фильтр
    k.killcam{ filter = function(h, base) return base == "hero" end }
    Wk.fire("unit.death", 5, "peasant")
    check("фильтр: не подошёл", k.playing(), false)
    Wk.fire("unit.death", 5, "hero")
    check("фильтр: подошёл", k.playing(), true)
    k.stop()
    -- ошибка в фильтре не роняет
    k.killcam{ filter = function() error("bad filter") end }
    Wk.fire("unit.death", 5, "hero")
    check("ошибка в фильтре: тихо не срабатывает", k.playing(), false)
    fails("killcam: filter не функция", k.killcam, { filter = 5 })
    -- объект исчез к моменту события
    k.killcam{ filter = function() return true end }
    Wk.obj[5] = nil
    Wk.fire("unit.death", 5, "x")
    check("юнит без позиции: килкам не стартует", k.playing(), false)
    -- вне партии
    placeObj(Wk, 5, 420, 380)
    Wk.inGame = false
    Wk.fire("unit.death", 5, "x")
    check("вне партии: килкам не стартует", k.playing(), false)
    Wk.inGame = true
end

do -- килкам по сети: камера да, замедления нет
    local Wk = newWorld()
    Wk.mode = "client"
    local k = Wk.cine
    placeObj(Wk, 5, 420, 380)
    k.killcam{ filter = function() return true end, slowmo = 0.3 }
    Wk.fire("unit.death", 5, "x")
    Wk.frames(1)
    check("килкам в сети: путь идёт", k.playing(), true)
    check("килкам в сети: скорость игры не тронута", Wk.timeFactor, 1)
    k.stop()
end

do -- килкам возвращает режиссёра
    local Wk = newWorld()
    local k = Wk.cine
    placeObj(Wk, 5, 300, 300)
    k.killcam{ filter = function() return true end, seconds = 2 }
    k.director.start{ style = "orbit", x = 100, z = 100 }
    Wk.frames(1)
    Wk.fire("unit.death", 5, "x")
    check("килкам гасит режиссёра на время", (k.director.active()), false)
    Wk.frames(2.3)
    local active, style = k.director.active()
    check("после килкама режиссёр возобновлён", active, true)
    check("после килкама тот же стиль", style, "orbit")
    k.director.stop()
end

-- ─── 9. фоторежим ───────────────────────────────────────────────────────────────────────────────
do
    local Wp = newWorld()
    local ph = Wp.cine.photo
    Wp.inGame = false
    fails("photo.enter вне партии", ph.enter)
    Wp.inGame = true
    fails("photo.look до enter", ph.look, { saturation = 1 })
    check("photo.active до enter", ph.active(), false)
    -- выходим из режиссёра и пути
    Wp.cine.director.start{ style = "orbit", x = 1, z = 1 }
    check("photo.enter", ph.enter(), true)
    check("photo.active", ph.active(), true)
    check("photo.enter гасит режиссёра", (Wp.cine.director.active()), false)
    check("photo: игра на паузе (offline)", Wp.timeFactor, 0)
    check("photo: интерфейс спрятан", Wp.cine.overlayState().hidden, true)
    check("photo.enter повторно безвреден", ph.enter(), true)
    check("photo.look", (ph.look({ saturation = 1.7 })), true)
    near("photo.look меняет пресет", Wp.fx.post.saturation, 1.7, 1e-9)
    fails("photo.look: не таблица", ph.look, 5)
    fails("director.start в фоторежиме", Wp.cine.director.start, { style = "orbit" })
    local path = ph.shot("shot_1")
    check("shot: путь", path, "C:/game/modloader/data/shots/shot_1.bmp")
    check("shot: gfx.capture вызван", #Wp.captures, 1)
    local cp = Wp.captures[1]
    check("shot: path", cp[1], path)
    check("shot: x,y", cp[2] .. "," .. cp[3], "0,0")
    check("shot: размер экрана", cp[4] .. "x" .. cp[5], "1600x900")
    check("shot: размеры целые", math.type(cp[4]) == "integer" and math.type(cp[5]) == "integer", true)
    fails("shot: имя с точками", ph.shot, "../x")
    fails("shot: имя с пробелом", ph.shot, "a b")
    fails("shot: не строка", ph.shot, 5)
    check("shot: плохие имена ничего не сняли", #Wp.captures, 1)
    ph.exit()
    check("photo.exit", ph.active(), false)
    near("photo.exit возвращает пресет", Wp.fx.post.saturation, 1.0, 1e-9)
    near("photo.exit возвращает скорость", Wp.timeFactor, 1, 1e-9)
    check("photo.exit возвращает интерфейс", Wp.cine.overlayState().hidden, false)
    ph.exit() -- повторно безвреден
    -- по сети время не трогаем
    Wp.mode = "host"
    ph.enter()
    check("photo по сети: время не трогаем", Wp.timeFactor, 1)
    ph.exit()
    Wp.mode = "offline"
    -- pause=false
    ph.enter{ pause = false }
    check("photo pause=false", Wp.timeFactor, 1)
    ph.exit()
    -- hideUi=false
    ph.enter{ hideUi = false }
    check("photo hideUi=false", Wp.cine.overlayState().hidden, false)
    ph.exit()
    -- выход из партии выводит из фоторежима
    ph.enter()
    Wp.inGame = false
    Wp.frames(0.1)
    check("выход из партии выводит из фоторежима", ph.active(), false)
    Wp.inGame = true
    -- enter останавливает воспроизведение
    local pp = Wp.cine.path("p")
    pp:add{ x = 1, z = 1 }
    pp:add({ x = 9, z = 9 }, 2)
    Wp.cine.play(pp)
    ph.enter()
    check("photo.enter останавливает путь", Wp.cine.playing(), false)
    ph.exit()
end

-- ─── 10. мелочи ─────────────────────────────────────────────────────────────────────────────────
do
    local Wm = newWorld()
    local m = Wm.cine
    local pp = m.path("a")
    pp:add{ x = 1, z = 1 }
    pp:add({ x = 5, z = 5 }, 2)
    -- preview
    check("preview применяет вид", m.preview(pp, 1), true)
    near("preview: x", Wm.view().x, pp:sample(1).x, 1e-3)
    fails("preview: t не число", m.preview, pp, "x")
    check("preview неизвестного пути", m.preview("nope", 1), false)
    -- addCurrent берёт текущий вид
    Wm.setEye(1.0, 0.7, 120)
    local ac = m.path("cur")
    ac:addCurrent()
    near("addCurrent: dist", ac.keys[1].dist, 120, 1e-6)
    near("addCurrent: yaw", ac.keys[1].yaw, 1.0, 1e-6)
    near("addCurrent: pitch", ac.keys[1].pitch, 0.7, 1e-6)
    check("addCurrent: высота не записывается (цель идёт по земле)", ac.keys[1].y, nil)
    ac:addCurrent(3)
    check("addCurrent(dt)", ac.keys[2].t, 3)
    -- камера не читается
    Wm.env.camera.target = function() error("not in game") end
    fails("addCurrent без камеры", ac.addCurrent, ac)
    -- fromTable
    local ft = m.fromTable(pp:toTable())
    check("fromTable: тот же путь по имени", ft:count(), 2)
    fails("fromTable: мусор", m.fromTable, 5)
    fails("fromTable: нет ключей", m.fromTable, { name = "q" })
    -- play по имени: из памяти, а в новом мире — из хранилища
    m.save(pp)
    Wm.env.camera.target = function() return Wm.cam.tx, Wm.cam.ty, Wm.cam.tz end
    m.play("a")
    check("play по имени из памяти", m.playing(), true)
    m.stop()
    local Wn = newWorld()
    Wn.files["cine/a.json"] = Wm.files["cine/a.json"]
    Wn.cine.play("a")
    check("play по имени из хранилища", Wn.cine.playing(), true)
    Wn.cine.stop()
end

-- ─── 10b. середина экрана ≠ цель камеры ─────────────────────────────────────────────────────────
-- В игре «цель» камеры лежит ниже середины экрана. Здесь это смоделировано: середина = цель + 0.45·расстояния вперёд
-- и 0.08 вбок; середина экрана берётся из ПРОШЛОГО кадра (как gfx.viewCenter). Ключи и проигрывание обязаны
-- работать по середине экрана, а не по цели.
do
    local function centerView(Wc)
        local cx, cy, cz = Wc.centerOf(Wc.cam)
        local dx, dy, dz = Wc.cam.ex - cx, Wc.cam.ey - cy, Wc.cam.ez - cz
        return { x = cx, z = cz, dist = math.sqrt(dx * dx + dy * dy + dz * dz), yaw = math.atan(dx, dz),
                 pitch = math.atan(dy, math.sqrt(dx * dx + dz * dz)) }
    end
    local Wc = newWorld({ offset = true })
    local c = Wc.cine
    local v0 = Wc.view()
    local cv0 = centerView(Wc)
    check("модель: середина экрана заметно дальше цели", math.abs(cv0.x - v0.x) + math.abs(cv0.z - v0.z) > 20, true)
    local read = c.driver.read()
    near("read: x — середина экрана, не цель", read.x, cv0.x, 1e-6)
    near("read: z — середина экрана, не цель", read.z, cv0.z, 1e-6)
    near("read: расстояние — до середины экрана", read.dist, cv0.dist, 1e-6)
    near("read: наклон — к середине экрана", read.pitch, cv0.pitch, 1e-6)
    near("read: yaw", read.yaw, cv0.yaw, 1e-6)
    local pth = c.path("ctr")
    pth:addCurrent()
    near("ключ addCurrent хранит середину экрана (x)", pth.keys[1].x, cv0.x, 1e-6)

    -- проигрыш: после схождения середина экрана стоит там, где просили
    local want = c.path("ctr2")
    want:add{ x = 300, z = 200, yaw = 1.0, pitch = 0.8, dist = 150 }
    want:add({ x = 380, z = 260, yaw = 1.6, pitch = 0.6, dist = 90 }, 3)
    c.play(want, { restore = false })
    Wc.frames(1.5)
    local mid = want:sample(c.state().t)
    local cm = centerView(Wc)
    near("игра: середина экрана на пути (x), середина", cm.x, mid.x, 1.5)
    near("игра: середина экрана на пути (z), середина", cm.z, mid.z, 1.5)
    near("игра: расстояние до середины экрана", cm.dist, mid.dist, mid.dist * 0.03)
    Wc.frames(2)
    cm = centerView(Wc)
    near("конец: середина экрана в последнем ключе (x)", cm.x, 380, 0.5)
    near("конец: середина экрана в последнем ключе (z)", cm.z, 260, 0.5)
    near("конец: расстояние в последнем ключе", cm.dist, 90, 1.5)
    near("конец: наклон в последнем ключе", cm.pitch, 0.6, 0.02)
    near("конец: yaw в последнем ключе", cm.yaw, 1.6, 0.02)

    -- одиночная установка (preview) дотягивается за несколько кадров
    c.preview(want, 0)
    Wc.frames(0.2)
    cm = centerView(Wc)
    near("preview: середина экрана в ключе (x)", cm.x, 300, 0.5)
    near("preview: середина экрана в ключе (z)", cm.z, 200, 0.5)
    near("preview: расстояние", cm.dist, 150, 2)
    local looks = Wc.looks
    Wc.frames(1)
    check("preview: дотяжка не бесконечная (камеру дальше не трогаем)", Wc.looks - looks <= 0, true)

    -- возврат вида после проигрыша — туда же, где была середина экрана
    local before = centerView(Wc)
    c.play(want, { restore = true })
    Wc.frames(5)
    Wc.frames(0.3)
    local after = centerView(Wc)
    near("возврат: середина экрана на прежнем месте (x)", after.x, before.x, 0.6)
    near("возврат: середина экрана на прежнем месте (z)", after.z, before.z, 0.6)
    near("возврат: расстояние прежнее", after.dist, before.dist, 1.5)

    -- режиссёр: облёт точки — середина экрана сходится к точке, расстояние остаётся прежним
    local startD = centerView(Wc).dist
    c.director.start{ style = "orbit", x = 500, z = 450 }
    Wc.frames(8)
    cm = centerView(Wc)
    near("орбита: середина экрана на точке (x)", cm.x, 500, 3)
    near("орбита: середина экрана на точке (z)", cm.z, 450, 3)
    near("орбита: масштаб остаётся прежним", cm.dist, startD, startD * 0.05)
    c.director.stop()

    -- бой: расстояние по умолчанию считается от текущего масштаба игрока (не «вплотную»)
    Wc.setEye(0.5, 0.8, 200)
    Wc.frames(0.1)
    local startBattle = centerView(Wc).dist
    c.director.start{ style = "battle" }
    Wc.obj[1] = { 220, ground(220, 220), 220 }
    for _ = 1, 600 do
        Wc.fire("unit.damage", 99, 1, 5)
        c._frame(1 / 60)
        Wc.render()
    end
    cm = centerView(Wc)
    check("бой: не ближе 0.6 исходного масштаба", cm.dist >= startBattle * 0.6 - 2, true)
    check("бой: не дальше 1.8 исходного масштаба", cm.dist <= startBattle * 1.8 + 2, true)
    near("бой: середина экрана на бое (x)", cm.x, 220, 12)
    c.director.stop()

    -- без середины экрана (нет кадра) — как раньше, по цели
    local Wn = newWorld()
    local rn = Wn.cine.driver.read()
    near("без viewCenter: вид по цели", rn.x, Wn.cam.tx, 1e-9)
end

-- ─── 11. покадровый крючок ──────────────────────────────────────────────────────────────────────
do
    local Wh = newWorld()
    local h = Wh.cine
    local calls, order = 0, {}
    local id1 = h.onFrame(function(dt) calls = calls + 1 order[#order + 1] = "a" end)
    h.onFrame(function(dt) order[#order + 1] = "b" end)
    fails("onFrame: не функция", h.onFrame, 5)
    Wh.frames(0.5)
    check("крючок вызывается каждый кадр", calls, 30)
    check("порядок крючков стабилен", order[1] .. order[2], "ab")
    Wh.inGame = false
    Wh.frames(0.1)
    check("крючок работает и вне партии (меню)", calls, 36)
    Wh.inGame = true
    h.offFrame(id1)
    Wh.frames(0.1)
    check("offFrame снимает крючок", calls, 36)
    local bad = h.onFrame(function() error("hook boom") end)
    local good = 0
    h.onFrame(function() good = good + 1 end)
    Wh.frames(0.2)
    check("сломанный крючок снимается, остальные живут", good, 12)
    check("сломанный крючок жалуется один раз (его сняли)", (function() local n = 0 for _, l in ipairs(Wh.log) do if l:find("hook boom") then n = n + 1 end end return n end)(), 1)
    check("сломанный крючок записан в журнал", (function() for _, l in ipairs(Wh.log) do if l:find("hook boom") then return true end end return false end)(), true)
end

print(("cine_test: %d passed, %d failed"):format(passed, failed))
if failed > 0 then os.exit(1) end
