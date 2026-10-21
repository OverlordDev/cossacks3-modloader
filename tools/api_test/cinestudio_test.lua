-- Проверки builtin/cinestudio/client.lua: разбор команд страницы, состояние для страницы, горячие клавиши, оверлей.
--
--   lua tools/api_test/cinestudio_test.lua [путь к client.lua]     (путь нужен проверке мутаций)
--
-- Настоящий api/77_cine.lua на подставных камере/gfx/хранилище; web, bridge, input и json — подставные.
-- Как это работает в самой игре (страница CEF, почтовый ящик, горячие клавиши) — здесь НЕ проверяется.

local here = arg[0]:match("^(.*)[/\\]") or "."
local root = here .. "/../.."
local clientPath = arg[1] or (root .. "/builtin/cinestudio/client.lua")

local passed, failed = 0, 0
local function check(title, got, want)
    local ok = got == want
    if type(want) == "number" and type(got) == "number" then ok = math.abs(got - want) < 1e-6 end
    if ok then passed = passed + 1 else
        failed = failed + 1
        print(("FAIL %s: got %s, want %s"):format(title, tostring(got), tostring(want)))
    end
end

-- ─── JSON (настоящий, как в игре): страница шлёт JSON-текст, client.lua отвечает JSON-литералами в JS ──────
local json = {}
local function esc(s)
    return '"' .. s:gsub('[%c"\\]', function(c)
        local map = { ['"'] = '\\"', ["\\"] = "\\\\", ["\n"] = "\\n", ["\r"] = "\\r", ["\t"] = "\\t" }
        return map[c] or string.format("\\u%04x", c:byte())
    end) .. '"'
end
function json.encode(v)
    local t = type(v)
    if t == "table" then
        local n = 0
        for _ in pairs(v) do n = n + 1 end
        if n == 0 then return "{}" end
        local isArr = true
        for i = 1, n do if v[i] == nil then isArr = false break end end
        local out = {}
        if isArr then
            for i = 1, n do out[i] = json.encode(v[i]) end
            return "[" .. table.concat(out, ",") .. "]"
        end
        local keys = {}
        for k in pairs(v) do keys[#keys + 1] = tostring(k) end
        table.sort(keys)
        for _, k in ipairs(keys) do out[#out + 1] = esc(k) .. ":" .. json.encode(v[k]) end
        return "{" .. table.concat(out, ",") .. "}"
    elseif t == "string" then return esc(v)
    elseif t == "number" then
        if v ~= v or v == math.huge or v == -math.huge then return "null" end
        return math.type(v) == "integer" and string.format("%d", v) or string.format("%.14g", v)
    elseif t == "boolean" then return tostring(v)
    end
    return "null"
end
function json.decode(text)
    local pos = 1
    local function ws() pos = text:find("%S", pos) or #text + 1 end
    local value
    local function str()
        local out = {}
        pos = pos + 1
        while true do
            local c = text:sub(pos, pos)
            if c == "" then error("unterminated string") end
            if c == '"' then pos = pos + 1 break end
            if c == "\\" then
                local n = text:sub(pos + 1, pos + 1)
                local map = { n = "\n", r = "\r", t = "\t", ['"'] = '"', ["\\"] = "\\", ["/"] = "/" }
                if n == "u" then
                    out[#out + 1] = utf8.char(tonumber(text:sub(pos + 2, pos + 5), 16))
                    pos = pos + 6
                else
                    out[#out + 1] = map[n] or error("bad escape")
                    pos = pos + 2
                end
            else
                out[#out + 1] = c
                pos = pos + 1
            end
        end
        return table.concat(out)
    end
    function value()
        ws()
        local c = text:sub(pos, pos)
        if c == "{" then
            pos = pos + 1
            local o = {}
            ws()
            if text:sub(pos, pos) == "}" then pos = pos + 1 return o end
            while true do
                ws()
                local k = str()
                ws()
                if text:sub(pos, pos) ~= ":" then error("expected :") end
                pos = pos + 1
                o[k] = value()
                ws()
                local d = text:sub(pos, pos)
                pos = pos + 1
                if d == "}" then return o end
                if d ~= "," then error("expected ,") end
            end
        elseif c == "[" then
            pos = pos + 1
            local a = {}
            ws()
            if text:sub(pos, pos) == "]" then pos = pos + 1 return a end
            while true do
                a[#a + 1] = value()
                ws()
                local d = text:sub(pos, pos)
                pos = pos + 1
                if d == "]" then return a end
                if d ~= "," then error("expected ,") end
            end
        elseif c == '"' then return str()
        elseif text:sub(pos, pos + 3) == "true" then pos = pos + 4 return true
        elseif text:sub(pos, pos + 4) == "false" then pos = pos + 5 return false
        elseif text:sub(pos, pos + 3) == "null" then pos = pos + 4 return nil
        else
            local num = text:match("^-?%d+%.?%d*[eE]?[+-]?%d*", pos)
            if not num or num == "" then error("bad json") end
            pos = pos + #num
            return math.tointeger(tonumber(num)) or tonumber(num)
        end
    end
    local ok, v = pcall(value)
    if not ok then return nil, "invalid JSON" end
    ws()
    if pos <= #text then return nil, "invalid JSON" end
    return v
end

-- ─── подставной мир ─────────────────────────────────────────────────────────────────────────────
local function ground(x, z) return 5 + 0.01 * x end

local function newWorld(opts)
    opts = opts or {}
    local W = { inGame = true, mode = "offline", timeFactor = 1, fx = { post = { saturation = 1.0, bloom = 0.1 } },
                files = {}, obj = {}, selected = {}, handlers = {}, queue = {}, evals = {}, binds = {}, captures = {},
                log = {}, web = { open = false, url = "", passthrough = nil, opens = 0, closes = 0 } }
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
                         "utf8", "coroutine" }) do env[k] = _G[k] end
    env._G = env
    env.os = { time = os.time, clock = os.clock, date = os.date, difftime = os.difftime }
    env.log = { info = function() end, warn = function(m) W.log[#W.log + 1] = "warn:" .. m end,
                error = function(m) W.log[#W.log + 1] = "error:" .. m end }
    env.game = { isInGame = function() return W.inGame end, mode = function() return W.mode end }
    -- как настоящий api/22_camera.lua: вне партии камера недоступна
    env.camera = { target = function() if not W.inGame then error("no active game") end return W.cam.tx, W.cam.ty, W.cam.tz end,
                   pos = function() if not W.inGame then error("no active game") end return W.cam.ex, W.cam.ey, W.cam.ez end }
    env.gfx = {
        camera = { look = function(t)
            W.cam.tx, W.cam.ty, W.cam.tz = t.target.x, t.target.y, t.target.z
            setEye(math.rad(t.yaw), math.rad(t.pitch), t.distance)
        end },
        fxName = function(k) return k end,
        fx = { get = function(k) return W.fx.post[k] end },
        preset = function(values) for k, v in pairs(values) do W.fx.post[k] = v end end,
        capture = function(path, x, y, w, h) W.captures[#W.captures + 1] = { path, x, y, w, h } end,
        GetTimeSpeedFactor = function() return W.timeFactor end,
        SetTimeSpeedFactor = function(v) W.timeFactor = v end,
    }
    env.native = { RayCastHeight = ground, GUIGetScreenWidth = function() return 1600 end,
                   GUIGetScreenHeight = function() return 900 end,
                   GetGameObjectPositionXByHandle = function(h) return W.obj[h] and W.obj[h][1] or error("no object") end,
                   GetGameObjectPositionYByHandle = function(h) return W.obj[h][2] end,
                   GetGameObjectPositionZByHandle = function(h) return W.obj[h][3] end }
    env.units = { selected = function() local c = {} for i, h in ipairs(W.selected) do c[i] = h end return c end }
    env.store = {
        write = function(ns, name, text) W.files[ns .. "/" .. name] = text return true end,
        read = function(ns, name) return W.files[ns .. "/" .. name] end,
        list = function(ns)
            local out = {}
            for k in pairs(W.files) do local n = k:match("^" .. ns .. "/(.*)$") if n then out[#out + 1] = n end end
            table.sort(out)
            return out
        end,
        remove = function(ns, name) local had = W.files[ns .. "/" .. name] ~= nil W.files[ns .. "/" .. name] = nil return had end,
        path = function(ns, name) return "C:/game/modloader/data/" .. ns .. (name and ("/" .. name) or "") end,
    }
    env.json = json
    env.events = { on = function(name, fn) W.handlers[name] = W.handlers[name] or {} table.insert(W.handlers[name], fn) return 1 end,
                   off = function() end }
    W.fire = function(name, ...) for _, fn in ipairs(W.handlers[name] or {}) do fn(name, ...) end end
    env.bridge = {
        post = function(ch, text) W.queue[ch] = W.queue[ch] or {} table.insert(W.queue[ch], text) return true end,
        poll = function(ch) local q = W.queue[ch] if q and #q > 0 then return table.remove(q, 1) end return nil end,
        clear = function(ch) local n = W.queue[ch] and #W.queue[ch] or 0 W.queue[ch] = {} return n end,
    }
    env.web = {
        open = function(name)
            W.web.open, W.web.opens = true, W.web.opens + 1
            W.web.url = "file:///C:/game/modloader/builtin/cinestudio/web/" .. name .. ".html"
        end,
        close = function() W.web.open, W.web.closes = false, W.web.closes + 1 end,
        isOpen = function() return W.web.open end,
        url = function() return W.web.url end,
        eval = function(js) W.evals[#W.evals + 1] = js end,
        passthrough = function(on) W.web.passthrough = on end,
    }
    env.input = { bind = function(combo, fn) W.binds[combo] = fn end }

    local function load(path)
        local chunk = assert(loadfile(path, "t", env))
        chunk()
    end
    load(root .. "/api/77_cine.lua")
    W.cine = env.cine
    load(clientPath)
    W.env = env
    W.frames = function(seconds, step)
        step = step or 1 / 60
        for _ = 1, math.floor(seconds / step + 0.5) do W.cine._frame(step) end
    end
    -- страница шлёт команду
    W.say = function(cmd, args)
        local msg = { cmd = cmd }
        for k, v in pairs(args or {}) do msg[k] = v end
        env.bridge.post("cinestudio", json.encode(msg))
    end
    W.send = function(cmd, args) W.say(cmd, args) W.frames(0.02) end
    -- последнее состояние, присланное странице
    W.state = function()
        for i = #W.evals, 1, -1 do
            local payload = W.evals[i]:match("^window%.cineStudio&&cineStudio%.onState%((.*)%)$")
            if payload then return json.decode(payload) end
        end
    end
    W.overlays = function()
        local out = {}
        for _, js in ipairs(W.evals) do
            local payload = js:match("^window%.cineStudio&&cineStudio%.onOverlay%((.*)%)$")
            if payload then out[#out + 1] = json.decode(payload) end
        end
        return out
    end
    W.view = function()
        local dx, dy, dz = W.cam.ex - W.cam.tx, W.cam.ey - W.cam.ty, W.cam.ez - W.cam.tz
        local flat = math.sqrt(dx * dx + dz * dz)
        return { x = W.cam.tx, z = W.cam.tz, yaw = math.atan(dx, dz), pitch = math.atan(dy, flat),
                 dist = math.sqrt(dx * dx + dy * dy + dz * dz) }
    end
    W.openWindow = function() W.binds["Ctrl+Shift+C"]() end
    return W
end

-- ─── 1. окно и рукопожатие ──────────────────────────────────────────────────────────────────────
local W = newWorld()
check("горячие клавиши зарегистрированы", (W.binds["Ctrl+Shift+C"] and W.binds["Ctrl+Shift+K"] and W.binds["Ctrl+Shift+P"]) ~= nil, true)
W.openWindow()
check("Ctrl+Shift+C открывает страницу studio", W.web.open and W.web.url:find("/cinestudio/web/studio.html", 1, true) ~= nil, true)
check("страница в режиме HUD", W.web.passthrough, true)
W.send("hello")
local st = W.state()
check("hello: состояние пришло", type(st), "table")
check("состояние: режим panel", st.mode, "panel")
check("состояние: inGame", st.inGame, true)
check("состояние: net", st.net, "offline")
check("состояние: canSlowmo offline", st.canSlowmo, true)
check("состояние: пути нет", st.path, nil)
check("состояние: директор выключен", st.director.on, false)
check("состояние: не в фоторежиме", st.photo, false)
check("состояние: play.playing=false", st.play.playing, false)
check("JS-вызов оформлен как window.cineStudio&&…", W.evals[#W.evals - 1]:sub(1, 33), "window.cineStudio&&cineStudio.onS")
-- второй Ctrl+Shift+C закрывает
W.binds["Ctrl+Shift+C"]()
check("повторное Ctrl+Shift+C закрывает", W.web.open, false)
W.openWindow()
check("снова открывается", W.web.open, true)
-- чужая страница не считается нашей
W.web.url = "file:///C:/game/modloader/mods/other/web/x.html"
W.evals = {}
W.frames(0.5)
check("чужая страница: состояние на неё не шлётся", #W.evals, 0)
W.web.url = "file:///C:/game/modloader/builtin/cinestudio/web/studio.html"
-- состояние идёт ~5 раз в секунду
W.evals = {}
W.frames(1)
local pushes = 0
for _, js in ipairs(W.evals) do if js:find("onState", 1, true) then pushes = pushes + 1 end end
check("состояние 5 раз в секунду", pushes >= 4 and pushes <= 6, true)

-- ─── 2. путь ────────────────────────────────────────────────────────────────────────────────────
W.send("addKey", { dt = 3 })
st = W.state()
check("addKey без пути создаёт path1", st.path and st.path.name, "path1")
check("addKey: первый ключ в t=0", st.path.keys[1].t, 0)
W.setEye(1.2, 0.6, 70)
W.cam.tx, W.cam.tz = 200, 160
W.setEye(1.2, 0.6, 70)
W.send("addKey", { dt = 4 })
W.setEye(2.0, 0.5, 50)
W.cam.tx, W.cam.tz = 260, 260
W.setEye(2.0, 0.5, 50)
W.send("addKey", { dt = 5 })
st = W.state()
check("три ключа", #st.path.keys, 3)
check("время ключей накапливается", st.path.keys[3].t, 9)
check("длительность", st.path.duration, 9)
check("ключ хранит позицию камеры", st.path.keys[2].x, 200)
check("ключ хранит расстояние", st.path.keys[3].dist, 50)
check("высота ключа не записывается (цель идёт по земле)", W.cine.getPath("path1").keys[2].y, nil)
W.send("setKeyTime", { i = 2, t = 6 })
st = W.state()
check("setKeyTime: время изменено", st.path.keys[2].t, 6)
check("setKeyTime: ключи отсортированы", st.path.keys[2].x, 200)
W.send("setKeyTime", { i = 2, t = 4 })
W.send("goKey", { i = 3 })
near = nil
check("goKey: камера на ключе", math.abs(W.view().x - 260) < 1e-3, true)
check("goKey: расстояние ключа", math.abs(W.view().dist - 50) < 1e-3, true)
W.setEye(0.1, 0.7, 111)
W.cam.tx, W.cam.tz = 55, 66
W.setEye(0.1, 0.7, 111)
W.send("updateKey", { i = 1 })
st = W.state()
check("updateKey: ключ взял текущую камеру (x)", st.path.keys[1].x, 55)
check("updateKey: время сохранилось", st.path.keys[1].t, 0)
check("updateKey: высота не записывается", W.cine.getPath("path1").keys[1].y, nil)
check("updateKey: расстояние", math.abs(st.path.keys[1].dist - 111) < 1e-6, true)
W.send("delKey", { i = 1 })
check("delKey", #W.state().path.keys, 2)
W.send("delKey", { i = 99 })
check("delKey несуществующего: ошибка в состоянии", type(W.state().error), "string")
check("ошибка очищена от пути файла", W.state().error:find("%.lua:%d+") == nil, true)
check("ошибка по-человечески", W.state().error, "no such key")
W.send("addKey", { dt = 3 })
check("следующая команда снимает ошибку", W.state().error, nil)
-- сохранение и загрузка
W.send("savePath")
check("savePath: файл создан", W.files["cine/path1.json"] ~= nil, true)
check("savePath: список сохранённых обновился", W.state().saved[1], "path1")
W.send("newPath", { name = "second" })
check("newPath: другой путь", W.state().path.name, "second")
check("newPath: пустой", #W.state().path.keys, 0)
W.send("newPath", { name = "bad name!" })
check("newPath: плохое имя — ошибка", type(W.state().error), "string")
W.send("loadPath", { name = "path1" })
check("loadPath: ключи вернулись", #W.state().path.keys, 3)
W.send("loadPath", { name = "nope" })
check("loadPath несуществующего: ошибка", type(W.state().error), "string")
W.send("selectPath", { name = "second" })
check("selectPath из памяти", W.state().path.name, "second")
W.send("deletePath", { name = "path1" })
check("deletePath: файла нет", W.files["cine/path1.json"], nil)
check("deletePath: список пуст", #W.state().saved, 0)
W.send("selectPath", { name = "path1" })
check("selectPath: путь остался в памяти", W.state().path.name, "path1")

-- ─── 3. воспроизведение ─────────────────────────────────────────────────────────────────────────
W.send("selectPath", { name = "path1" })
W.send("play", { speed = 2, loop = false, letterbox = true, fade = false })
st = W.state()
check("play: идёт", st.play.playing, true)
check("play: скорость", st.play.speed, 2)
W.frames(1)
check("play: время идёт", W.state().play.t > 1.5, true)
W.send("pause", { on = true })
local tp = W.state().play.t
W.frames(1)
check("pause: стоит", W.state().play.t, tp)
check("pause: флаг в состоянии", W.state().play.paused, true)
W.send("pause", { on = false })
W.send("seek", { t = 1 })
check("seek", math.abs(W.state().play.t - 1) < 0.1, true)
W.send("speed", { v = 0.5 })
check("speed", W.state().play.speed, 0.5)
W.send("stop")
check("stop", W.state().play.playing, false)
W.send("previewAt", { t = 4 })
check("previewAt: камера на пути", math.abs(W.view().x - W.cine.getPath("path1"):sample(4).x) < 1e-3, true)
W.send("play", {})
W.send("goKey", { i = 1 })
check("goKey во время игры останавливает путь", W.state().play.playing, false)
W.send("play", { loop = true })
W.frames(12)
check("петля: всё ещё играет", W.state().play.playing, true)
W.send("stop")
W.send("newPath", { name = "tiny" })
W.send("play", {})
check("play пустого пути: ошибка вместо падения", type(W.state().error), "string")
check("play пустого пути: не играет", W.state().play.playing, false)
W.send("selectPath", { name = "path1" })

-- ─── 4. режиссёр, килкам ────────────────────────────────────────────────────────────────────────
W.send("director", { style = "orbit" })
check("director orbit: включён", W.state().director.on, true)
check("director orbit: стиль", W.state().director.style, "orbit")
local looksView = W.view()
W.frames(2)
check("director orbit: камера ведёт", W.view().yaw ~= looksView.yaw, true)
W.send("directorStop")
check("directorStop", W.state().director.on, false)
W.send("director", { style = "dance" })
check("director: плохой стиль — ошибка", type(W.state().error), "string")
W.send("director", { style = "battle" })
check("director battle", W.state().director.style, "battle")
W.send("directorStop")
W.send("killcam", { on = true, slowmo = true, seconds = 3 })
check("killcam: включён", W.state().killcam, true)
W.obj[5] = { 300, ground(300, 300), 300 }
W.selected = { 5 }
W.frames(0.5)
W.fire("unit.death", 5, "x")
check("килкам сработал на выделенном", W.cine.playing(), true)
W.cine.stop()
W.send("killcam", { on = false })
check("killcam: выключен", W.state().killcam, false)
W.fire("unit.death", 5, "x")
check("килкам выключен — не срабатывает", W.cine.playing(), false)
W.send("slowmo", { factor = 0.4, seconds = 1 })
check("slowmo: включилось", W.cine.slowmoActive(), true)
W.frames(2)
W.mode = "host"
W.send("slowmo", { factor = 0.4, seconds = 1 })
check("slowmo по сети: ошибка со странице", type(W.state().error), "string")
check("slowmo по сети: canSlowmo=false", W.state().canSlowmo, false)
W.mode = "offline"

-- ─── 5. оверлей ─────────────────────────────────────────────────────────────────────────────────
W.evals = {}
W.send("letterbox", { on = true })
W.frames(1)
local ovs = W.overlays()
check("оверлей: события идут на страницу", #ovs > 5, true)
check("оверлей: полосы раскрылись", ovs[#ovs].bars, 0.11)
W.send("fade", { to = "white", seconds = 0.5 })
W.frames(1)
ovs = W.overlays()
check("оверлей: белое затемнение", ovs[#ovs].fadeColor, "white")
check("оверлей: затемнение полностью", ovs[#ovs].fade, 1)
W.send("fade", { to = "clear", seconds = 0.5 })
W.send("letterbox", { on = false })
W.send("title", { text = "Полтава", sub = "1709", seconds = 3 })
W.frames(1.5)
ovs = W.overlays()
check("оверлей: титр дошёл", ovs[#ovs].title and ovs[#ovs].title.text, "Полтава")
check("оверлей: подпись титра", ovs[#ovs].title.sub, "1709")
W.send("title", { text = string.rep("я", 500), seconds = 3 })
ovs = W.overlays()
check("оверлей: длинный титр обрезан", #ovs[#ovs].title.text <= 240, true)
W.frames(4)
-- hello присылает и оверлей
W.evals = {}
W.send("hello")
check("hello: присылает и оверлей", #W.overlays() >= 1, true)

-- ─── 6. фоторежим ───────────────────────────────────────────────────────────────────────────────
W.send("photoEnter", {})
st = W.state()
check("фото: вошли", st.photo, true)
check("фото: игра на паузе", W.timeFactor, 0)
check("фото: значения полей пришли", st.look and st.look.saturation, 1.0)
W.send("photoLook", { saturation = 1.7, bloom = 0.3 })
check("фото: насыщенность", W.fx.post.saturation, 1.7)
check("фото: свечение", W.fx.post.bloom, 0.3)
W.send("photoLook", { saturation = 99 })
check("фото: значение ограничено", W.fx.post.saturation, 2)
W.send("photoLook", { evil = 5, saturation = "x" })
check("фото: чужие и мусорные поля игнорируются", W.fx.post.evil, nil)
W.send("photoShot", { name = "my_shot" })
check("фото: снимок", W.captures[1] and W.captures[1][1], "C:/game/modloader/data/shots/my_shot.bmp")
check("фото: путь в состоянии", W.state().lastShot, "C:/game/modloader/data/shots/my_shot.bmp")
check("фото: размер экрана", W.captures[1][4] .. "x" .. W.captures[1][5], "1600x900")
W.send("photoShot", { name = "../evil" })
check("фото: плохое имя — автоимя", W.captures[2][1], "C:/game/modloader/data/shots/shot_001.bmp")
W.send("photoShot", {})
check("фото: автоимена нумеруются", W.captures[3][1], "C:/game/modloader/data/shots/shot_002.bmp")
W.send("photoExit")
check("фото: вышли", W.state().photo, false)
check("фото: скорость вернулась", W.timeFactor, 1)
check("фото: насыщенность вернулась", W.fx.post.saturation, 1.0)
-- горячие клавиши
W.binds["Ctrl+Shift+P"]()
check("Ctrl+Shift+P: вход в фоторежим", W.cine.photo.active(), true)
check("Ctrl+Shift+P: страница не показывает панель (UI спрятан)", W.cine.overlayState().hidden, true)
W.binds["Ctrl+Shift+P"]()
check("Ctrl+Shift+P: снимок", #W.captures, 4)
W.binds["Ctrl+Shift+C"]()
check("Ctrl+Shift+C в фоторежиме выходит из него", W.cine.photo.active(), false)
check("Ctrl+Shift+C в фоторежиме не закрывает окно", W.web.open, true)
local keysBefore = #W.state().path.keys
W.binds["Ctrl+Shift+K"]()
check("Ctrl+Shift+K добавляет ключ", #W.state().path.keys, keysBefore + 1)

-- ─── 7. почта: мусор, лавина, чужие команды ──────────────────────────────────────────────────────
W.queue.cinestudio = {}
W.say("hello")
W.queue.cinestudio[#W.queue.cinestudio + 1] = "not json {"
W.queue.cinestudio[#W.queue.cinestudio + 1] = "42"
W.queue.cinestudio[#W.queue.cinestudio + 1] = '{"cmd":5}'
W.say("nope_cmd")
W.frames(0.1)
check("мусор в почте не роняет", true, true)
check("неизвестная команда: ошибка в состоянии", W.state().error, "unknown command: nope_cmd")
W.queue.cinestudio = {}
for _ = 1, 100 do W.say("pause", { on = false }) end
W.frames(1 / 60)
check("не больше 16 команд за кадр", #W.queue.cinestudio, 84)
W.frames(0.2)
check("остальные разобраны следом", #W.queue.cinestudio, 0)
-- открытие чистит старую почту
W.web.open = false
W.queue.cinestudio = { '{"cmd":"stop"}', '{"cmd":"stop"}' }
W.openWindow()
check("открытие окна очищает почту прошлого сеанса", #W.queue.cinestudio, 0)

-- ─── 8. вне партии ──────────────────────────────────────────────────────────────────────────────
W.inGame = false
W.send("hello")
check("вне партии: inGame=false", W.state().inGame, false)
W.send("addKey", { dt = 3 })
check("вне партии: addKey — ошибка, а не падение", type(W.state().error), "string")
W.binds["Ctrl+Shift+P"]()
check("вне партии: Ctrl+Shift+P ничего не делает", W.cine.photo.active(), false)
W.inGame = true

-- ─── 9. оверлей без страницы: окно открывается само и закрывается ───────────────────────────────
do
    local Wa = newWorld()
    check("страницы нет", Wa.web.open, false)
    Wa.cine.letterbox(true)
    Wa.frames(0.3)
    check("оверлей от чужого мода: окно открылось само", Wa.web.open, true)
    check("авто-окно в режиме HUD", Wa.web.passthrough, true)
    check("авто-окно: открыто один раз", Wa.web.opens, 1)
    Wa.send("hello")
    check("авто-окно: режим overlay (без панели)", Wa.state().mode, "overlay")
    Wa.frames(2)
    check("пока оверлей жив, окно остаётся", Wa.web.open, true)
    Wa.cine.letterbox(false, nil, 0.3)
    Wa.frames(0.8)
    check("оверлей погас, но льгота ещё идёт", Wa.web.open, true)
    Wa.frames(1.5)
    check("оверлей погас — окно закрылось само", Wa.web.open, false)
    check("закрыто один раз", Wa.web.closes, 1)
    -- повторно открывается при новом оверлее
    Wa.cine.title("Привет", nil, 2)
    Wa.frames(0.3)
    check("новый оверлей — окно снова открылось", Wa.web.open, true)
    -- пользователь нажал Ctrl+Shift+C на авто-окне: оно становится обычным и не закрывается
    Wa.binds["Ctrl+Shift+C"]()
    check("Ctrl+Shift+C на авто-окне не закрывает его", Wa.web.open, true)
    Wa.frames(4)
    check("после этого окно не закрывается само", Wa.web.open, true)
    Wa.send("hello")
    check("режим стал panel", Wa.state().mode, "panel")

    -- чужая страница на экране: оверлей её не вытесняет
    local Wb = newWorld()
    Wb.web.open = true
    Wb.web.url = "file:///C:/game/modloader/builtin/modhub/web/hub.html"
    Wb.cine.letterbox(true)
    Wb.frames(0.5)
    check("чужая страница не вытесняется оверлеем", Wb.web.opens, 0)
end

print(("cinestudio_test: %d passed, %d failed"):format(passed, failed))
if failed > 0 then os.exit(1) end
