-- cine — кинематографический набор: пути камеры, режиссёр боя, килкам, слоу-мо, киношные полосы и затемнения, фоторежим.
--
-- Только картинка у этого игрока (client): на ход партии не влияет. Исключение — замедление времени (cine.slowmo): оно
-- меняет скорость игры и потому разрешено только в одиночной игре (game.mode() == "offline").
-- Покадровая работа идёт от C++ (cine._frame(dt) каждый кадр, в том числе когда игра на паузе).
--
-- ─── Пути камеры ───────────────────────────────────────────────────────────────────────────────────
--   local p = cine.path("flyover")
--   p:add{ x = 100, z = 100, yaw = 0.5, pitch = 0.9, dist = 140 }          -- первая точка (t = 0)
--   p:add({ x = 220, z = 160, yaw = 1.4, pitch = 0.6, dist = 70 }, 4)       -- через 4 с
--   p:add({ x = 260, z = 260, yaw = 2.4, pitch = 0.45, dist = 45, fx = { saturation = 1.25 } }, 5)
--   p:addCurrent(3)                                                         -- ещё одна точка = то, что сейчас на экране
--   cine.play(p, { speed = 1, letterbox = true, loop = false, onEnd = function() end })
--   cine.pause(true) / cine.seek(2.5) / cine.speed(0.5) / cine.stop()
--   cine.save(p) / cine.load("flyover") / cine.list() / cine.delete("flyover")      -- файлы в modloader/data/cine
-- Точка камеры: x, z — куда смотрим (y — высота земли + lift, если не задана), yaw (рад.), pitch (рад., вниз),
-- dist — расстояние до точки. fx — необязательные поля пресета пост-обработки (gfx.preset), меняются плавно вдоль пути.
-- Между точками — кубическая кривая (Эрмита) по времени; yaw идёт кратчайшим путём; начало и конец мягкие.
--
-- ─── Режиссёр ──────────────────────────────────────────────────────────────────────────────────────
--   cine.director.start{ style = "battle" }     -- сам находит, где бой (по unit.damage / unit.death), и плавно ведёт камеру
--   cine.director.start{ style = "follow", target = handle }     -- следить за юнитом (по умолчанию — выделенным)
--   cine.director.start{ style = "orbit", x = 100, z = 100 }     -- облёт точки
--   cine.director.stop()
-- Если игрок сам двинул камеру, режиссёр на несколько секунд уступает.
--
-- ─── Прочее ────────────────────────────────────────────────────────────────────────────────────────
--   cine.killcam{ seconds = 3.5, slowmo = 0.35 }  -- при гибели выделенного юнита — облёт места гибели в замедлении
--   cine.slowmo(0.3, 2)                           -- замедлить игру на 2 с (только offline)
--   cine.letterbox(true) / cine.fade("black", 1.5) / cine.fade("clear", 1) / cine.title("Полтава", "1709", 4)
--   cine.photo.enter() ... cine.photo.look{ saturation = 1.2, bloom = 0.12 } ... cine.photo.shot("name") ... cine.photo.exit()
--   cine.on("overlay", function(state) ... end)  -- события: play, stop, end, overlay, photo, director, killcam
-- Окно управления (путь, режиссёр, фоторежим, полосы) — builtin/cinestudio, Ctrl+Shift+C.

if type(rawget(_ENV, "gfx")) ~= "table" or type(rawget(_ENV, "store")) ~= "table" then
    return -- нет графики (server-окружение): модуль только для client
end

cine = {}

local floor, min, max, abs, sqrt, sin, cos, atan, exp = math.floor, math.min, math.max, math.abs, math.sqrt, math.sin,
    math.cos, math.atan, math.exp
local TAU = math.pi * 2

local function clamp(v, lo, hi) if v < lo then return lo elseif v > hi then return hi end return v end
local function number(v, name, default)
    if v == nil then return default end
    local n = tonumber(v)
    if not n or n ~= n or n == math.huge or n == -math.huge then
        error("cine: " .. name .. " must be a number", 3)
    end
    return n
end
local function report(level, msg)
    local l = rawget(_ENV, "log")
    if type(l) == "table" and type(l[level]) == "function" then pcall(l[level], "cine: " .. msg) end
end

-- ═══ слушатели ═══════════════════════════════════════════════════════════════════════════════════
local listeners = {}
local nextListener = 0
function cine.on(event, fn)
    if type(fn) ~= "function" then error("cine.on: pass a function", 2) end
    nextListener = nextListener + 1
    listeners[nextListener] = { event = event, fn = fn }
    return nextListener
end
function cine.off(id) listeners[id] = nil end
local function emit(event, ...)
    local ids = {}
    for id in pairs(listeners) do ids[#ids + 1] = id end
    table.sort(ids)
    for _, id in ipairs(ids) do
        local l = listeners[id]
        if l and (l.event == event or l.event == "*") then
            local ok, err = pcall(l.fn, event, ...)
            if not ok then report("error", "listener for '" .. event .. "': " .. tostring(err)) end
        end
    end
end

-- ═══ драйвер: чтение и установка камеры ═════════════════════════════════════════════════════════
-- Через него идёт всё общение с игрой, поэтому тесты подставляют свой (cine.setDriver).
local D = {}
cine.driver = D

function D.inGame()
    local g = rawget(_ENV, "game")
    return type(g) == "table" and type(g.isInGame) == "function" and g.isInGame()
end

function D.mode()
    local g = rawget(_ENV, "game")
    if type(g) == "table" and type(g.mode) == "function" then return g.mode() end
    return "offline"
end

function D.ground(x, z)
    local ok, h = pcall(function() return native.RayCastHeight(x, z) end)
    if ok and type(h) == "number" then return h end
    return 0
end

-- ─── что видит игрок и что знает движок ─────────────────────────────────────────────────────────
-- У камеры игры «цель» (camera.target) — не середина экрана: по ощущению и по журналам она лежит заметно ниже
-- (gfx.lights.here{} поэтому и ставят в gfx.viewCenter, а не в цель). Если записывать цель, ключи пути выглядят
-- «не по центру», а при проигрыше кадр съезжает. Поэтому вид у cine — по СЕРЕДИНЕ ЭКРАНА (gfx.viewCenter: точка земли
-- под серединой кадра), а между этим видом и тем, что принимает движок (цель + глаз), считается поправка из замеров.
--   D.readRaw()  — сырое состояние движка: цель T и глаз E (x,y,z — цель; ex,ey,ez — глаз; углы и расстояние T->E)
--   D.read()     — вид по середине экрана: x,y,z — точка земли в середине кадра; yaw/pitch/dist — от неё к глазу
--   D.apply(v)   — поставить такой вид (середина экрана -> v.x,v.z)
-- Середина экрана берётся из ПОСЛЕДНЕГО отрисованного кадра, поэтому поправка пересчитывается каждый кадр, а
-- одиночная установка (preview, возврат вида) дотягивается ещё несколько кадров (D.hold).
function D.readRaw()
    local ok, tx, ty, tz, ex, ey, ez = pcall(function()
        local a, b, c = camera.target()
        local d, e, f = camera.pos()
        return a, b, c, d, e, f
    end)
    if not ok or type(tx) ~= "number" or type(ex) ~= "number" then return nil end
    local dx, dy, dz = ex - tx, ey - ty, ez - tz
    local dist = sqrt(dx * dx + dy * dy + dz * dz)
    if dist < 0.01 then return nil end
    return { x = tx, y = ty, z = tz, ex = ex, ey = ey, ez = ez, yaw = atan(dx, dz),
             pitch = atan(dy, sqrt(dx * dx + dz * dz)), dist = dist }
end

-- Точка земли в середине экрана по последнему кадру; nil — нет кадра/нет функции.
function D.center()
    local f = gfx.viewCenter
    if type(f) ~= "function" then return nil end
    local ok, x, y, z = pcall(f)
    if ok and type(x) == "number" and type(z) == "number" and x == x and z == z then return x, y or 0, z end
    return nil
end

-- Поправка между видом по середине экрана и сырым: углы — разностью, расстояния и сдвиг по земле — долями расстояния
-- (так они не зависят от масштаба). nil — середину экрана узнать не удалось.
local function calibrate(raw)
    local cx, cy, cz = D.center()
    if not cx then return nil end
    local ax, ay, az = raw.ex - cx, raw.ey - cy, raw.ez - cz
    local da = sqrt(ax * ax + ay * ay + az * az)
    local flat = sqrt(ax * ax + az * az)
    if da < 1 or flat < 1e-3 then return nil end
    local viewV = { x = cx, y = cy, z = cz, yaw = atan(ax, az), pitch = atan(ay, flat), dist = da }
    -- сдвиг середины экрана относительно цели, в осях взгляда: вперёд (по направлению от глаза к цели) и вбок
    local sy, cyw = sin(raw.yaw), cos(raw.yaw)
    local rx, rz = cx - raw.x, cz - raw.z
    local fwd = rx * -sy + rz * -cyw
    local side = rx * cyw + rz * -sy
    local cal = { dyaw = 0, dp = viewV.pitch - raw.pitch, rd = da / raw.dist,
                  fr = fwd / raw.dist, sr = side / raw.dist }
    cal.dyaw = ((viewV.yaw - raw.yaw + math.pi) % TAU) - math.pi
    -- здравый смысл: сдвиг в пределах пары расстояний, расстояние не сжалось и не разбухло в разы
    if abs(cal.fr) > 3 or abs(cal.sr) > 3 or cal.rd < 0.2 or cal.rd > 5 then return nil end
    return cal, viewV
end

function D.read()
    local raw = D.readRaw()
    if not raw then return nil end
    local _, viewV = calibrate(raw)
    return viewV or raw
end

D.cal = nil
local calLogged = 0

-- Ставит вид целиком: gfx.camera.look (api GfxApi) кладёт его в именованную камеру и загружает — иначе после поворота
-- управление игрока оказывалось бы зеркальным. Углы там в градусах. noHold — вызывающий сам ставит вид каждый кадр.
function D.apply(v, noHold)
    local raw = D.readRaw()
    local cal = raw and calibrate(raw) or nil
    if cal then
        D.cal = cal
        if calLogged < 3 then
            calLogged = calLogged + 1
            report("info", ("camera offsets: centre is %.2f of the distance ahead of the target, %.2f aside; "
                .. "pitch %+.1f deg, distance x%.2f"):format(cal.fr, cal.sr, math.deg(cal.dp), cal.rd))
        end
    else
        cal = D.cal -- кадра нет (первый кадр партии): берём прошлую поправку, а нет её — ставим как есть
    end
    local ye, pe, de, tx, tz, ty = v.yaw, v.pitch, v.dist, v.x, v.z, v.y
    if cal then
        ye = v.yaw - cal.dyaw
        pe = clamp(v.pitch - cal.dp, 0.05, 1.55)
        de = max(1, v.dist / cal.rd)
        local sy, cyw = sin(ye), cos(ye)
        local fwd, side = cal.fr * de, cal.sr * de
        tx = v.x - (fwd * -sy + side * cyw)
        tz = v.z - (fwd * -cyw + side * -sy)
        ty = D.ground(tx, tz) + (v.y - D.ground(v.x, v.z)) -- та же «надбавка» над землёй, что у середины экрана
    end
    gfx.camera.look{ pitch = math.deg(pe), yaw = math.deg(ye), distance = de, target = { x = tx, y = ty, z = tz } }
    D.hold = (not noHold and cal) and { v = { x = v.x, y = v.y, z = v.z, yaw = v.yaw, pitch = v.pitch, dist = v.dist }, n = 40 } or nil
end

function D.pos(h)
    local ok, x, y, z = pcall(function()
        return native.GetGameObjectPositionXByHandle(h), native.GetGameObjectPositionYByHandle(h),
               native.GetGameObjectPositionZByHandle(h)
    end)
    if ok and type(x) == "number" and x == x then return x, y, z end
    return nil
end

function D.selected()
    local ok, list = pcall(function() return units.selected() end)
    if ok and type(list) == "table" then return list end
    return {}
end

function D.screen()
    local ok, w, h = pcall(function() return native.GUIGetScreenWidth(), native.GUIGetScreenHeight() end)
    if ok and type(w) == "number" and w > 0 then return w, h end
    return 1920, 1080
end

function D.timeFactor()
    local ok, v = pcall(function() return gfx.GetTimeSpeedFactor() end)
    if ok and type(v) == "number" then return v end
    return 1
end
function D.setTimeFactor(v) gfx.SetTimeSpeedFactor(v) end

-- gfx.snapshot() поля пресета пост-обработки (saturation, bloom, ...) НЕ охватывает, поэтому исходные значения тех полей,
-- которых коснулись мы сами, запоминаем отдельно (FX ниже).
function D.fxRead(key) return gfx.fx.get(gfx.fxName(key)) end
function D.fxSet(values) gfx.preset(values) end
function D.capture(path, w, h) gfx.capture(path, 0, 0, w, h) end

function cine.setDriver(t)
    for k, v in pairs(t) do D[k] = v end
end

-- ═══ математика пути ═════════════════════════════════════════════════════════════════════════════
local EASE = {
    linear = function(u) return u end,
    smooth = function(u) return u * u * (3 - 2 * u) end,
    ["in"] = function(u) return u * u end,
    out = function(u) return 1 - (1 - u) * (1 - u) end,
    inout = function(u) return u < 0.5 and 2 * u * u or 1 - 2 * (1 - u) * (1 - u) end,
    smoother = function(u) return u * u * u * (u * (6 * u - 15) + 10) end,
}
cine.ease = EASE

local FIELDS = { "x", "z", "y", "yaw", "pitch", "dist" }

local Path = {}
Path.__index = Path
local paths = {}

local function newPath(name, opts)
    opts = opts or {}
    return setmetatable({ name = name, keys = {}, ease = opts.ease or "linear", tension = opts.tension or 0.5,
                          lift = opts.lift or 0, dirty = true }, Path)
end

function cine.path(name, opts)
    if type(name) ~= "string" or not name:match("^[%w_%-]+$") or #name > 40 then
        error("cine.path: name must be 1-40 letters, digits, _ or -", 2)
    end
    local p = newPath(name, opts)
    paths[name] = p
    return p
end

function cine.getPath(name) return paths[name] end

local function checkView(v, where)
    if type(v) ~= "table" then error("cine." .. where .. ": pass a table { x=, z=, yaw=, pitch=, dist= }", 3) end
    local k = {
        x = number(v.x, "x"), z = number(v.z, "z"), y = v.y ~= nil and number(v.y, "y") or nil,
        yaw = number(v.yaw, "yaw", 0), pitch = clamp(number(v.pitch, "pitch", 0.8), 0.05, 1.55),
        dist = max(5, number(v.dist, "dist", 90)),
        ease = v.ease,
    }
    if k.x == nil or k.z == nil then error("cine." .. where .. ": x and z are required", 3) end
    if v.fx ~= nil then
        if type(v.fx) ~= "table" then error("cine." .. where .. ": fx must be a table of numbers", 3) end
        k.fx = {}
        for name, value in pairs(v.fx) do
            if type(value) == "number" then k.fx[name] = value end
        end
    end
    return k
end

function Path:insert(t, view)
    t = number(t, "t")
    if t < 0 then error("cine: key time must be >= 0", 2) end
    local k = checkView(view, "path:insert")
    k.t = t
    -- ключ с тем же временем заменяется
    for i, other in ipairs(self.keys) do
        if abs(other.t - t) < 1e-6 then self.keys[i] = k self.dirty = true return k end
    end
    self.keys[#self.keys + 1] = k
    table.sort(self.keys, function(a, b) return a.t < b.t end)
    self.dirty = true
    return k
end

-- add(view [, dt]): следующая точка через dt секунд после последней (первая — в t = 0).
function Path:add(view, dt)
    local last = self.keys[#self.keys]
    local t = last and (last.t + number(dt, "dt", 2)) or 0
    if last and t <= last.t then error("cine: dt must be > 0", 2) end
    return self:insert(t, view)
end

function Path:addCurrent(dt)
    local v = D.read()
    if not v then error("cine: cannot read the camera (are you in a match?)", 2) end
    v.y = nil -- высоту берём по земле каждый кадр: цель скользит по рельефу, а не по числам записи
    return self:add(v, dt)
end

function Path:remove(i)
    if self.keys[i] then table.remove(self.keys, i) self.dirty = true end
end
function Path:clear() self.keys = {} self.dirty = true end
function Path:duration() local last = self.keys[#self.keys] return last and last.t or 0 end
function Path:count() return #self.keys end

-- Развёртка yaw: соседние ключи отличаются меньше чем на π — камера крутится кратчайшим путём.
function Path:prepare()
    if not self.dirty then return end
    local prev
    for _, k in ipairs(self.keys) do
        k.uyaw = k.yaw
        if prev then
            while k.uyaw - prev > math.pi do k.uyaw = k.uyaw - TAU end
            while k.uyaw - prev < -math.pi do k.uyaw = k.uyaw + TAU end
        end
        prev = k.uyaw
    end
    self.dirty = false
end

local function comp(k, name)
    if name == "yaw" then return k.uyaw end
    return k[name]
end

local function hermite(p0, p1, m0, m1, dt, u)
    local u2, u3 = u * u, u * u * u
    return (2 * u3 - 3 * u2 + 1) * p0 + (u3 - 2 * u2 + u) * dt * m0 + (-2 * u3 + 3 * u2) * p1 + (u3 - u2) * dt * m1
end

-- Скорость (наклон) в ключе i по соседям; на краях — 0 (мягкий старт и остановка).
local function slope(keys, i, getter, tension)
    local n = #keys
    if i <= 1 or i >= n then return 0 end
    local a, b = keys[i - 1], keys[i + 1]
    local dt = b.t - a.t
    if dt <= 0 then return 0 end
    local va, vb = getter(a), getter(b)
    if va == nil or vb == nil then return 0 end -- у соседа нет этого поля (высота y)
    return tension * 2 * (vb - va) / dt
end

-- sample(t) -> вид { x, y, z, yaw, pitch, dist, fx = {...} } (y может быть nil: тогда земля + lift).
function Path:sample(t)
    local keys = self.keys
    local n = #keys
    if n == 0 then return nil end
    self:prepare()
    if n == 1 then
        local k = keys[1]
        return { x = k.x, y = k.y, z = k.z, yaw = k.yaw, pitch = k.pitch, dist = k.dist, fx = k.fx }
    end
    t = clamp(t, keys[1].t, keys[n].t)
    local i = 1
    while i < n - 1 and keys[i + 1].t <= t do i = i + 1 end
    local a, b = keys[i], keys[i + 1]
    local span = b.t - a.t
    local u = span > 0 and (t - a.t) / span or 1
    local easeFn = EASE[a.ease or self.ease] or EASE.linear
    local ue = easeFn(u)
    local out = {}
    for _, name in ipairs(FIELDS) do
        local pa, pb
        if name == "y" then
            -- высота: если у обоих ключей задана — интерполируем, иначе оставляем nil (земля + lift)
            if a.y ~= nil and b.y ~= nil then pa, pb = a.y, b.y end
        else
            pa, pb = comp(a, name), comp(b, name)
        end
        if pa ~= nil then
            local get = function(k) return comp(k, name) end
            local m0, m1 = slope(keys, i, get, self.tension), slope(keys, i + 1, get, self.tension)
            -- ease меняет только время внутри сегмента; углы/расстояния при ease ~= linear берём прямой интерполяцией
            if easeFn == EASE.linear then
                out[name] = hermite(pa, pb, m0, m1, span, ue)
            else
                out[name] = pa + (pb - pa) * ue
            end
        end
    end
    out.pitch = clamp(out.pitch, 0.05, 1.55)
    out.dist = max(5, out.dist)
    -- пост-обработка: поля, заданные в обоих ключах
    if a.fx and b.fx then
        out.fx = {}
        for name, va in pairs(a.fx) do
            local vb = b.fx[name]
            if vb ~= nil then out.fx[name] = va + (vb - va) * (EASE.smooth(u)) end
        end
    end
    return out
end

function Path:toTable()
    local keys = {}
    for i, k in ipairs(self.keys) do
        keys[i] = { t = k.t, x = k.x, z = k.z, y = k.y, yaw = k.yaw, pitch = k.pitch, dist = k.dist, ease = k.ease, fx = k.fx }
    end
    return { name = self.name, ease = self.ease, tension = self.tension, lift = self.lift, keys = keys }
end

function cine.fromTable(t)
    if type(t) ~= "table" or type(t.keys) ~= "table" then error("cine.fromTable: not a path", 2) end
    local p = cine.path(t.name or "unnamed", { ease = t.ease, tension = t.tension, lift = t.lift })
    for _, k in ipairs(t.keys) do p:insert(k.t, k) end
    return p
end

-- ═══ хранение ═══════════════════════════════════════════════════════════════════════════════════
function cine.save(path)
    if type(path) == "string" then path = paths[path] end
    if type(path) ~= "table" or not path.toTable then error("cine.save: pass a path", 2) end
    local text = json.encode(path:toTable(), true)
    local ok, err = store.write("cine", path.name .. ".json", text)
    if not ok then error("cine.save: " .. tostring(err), 2) end
    return true
end

function cine.load(name)
    local text = store.read("cine", tostring(name) .. ".json")
    if not text then return nil, "no saved path '" .. tostring(name) .. "'" end
    local t, err = json.decode(text)
    if not t then return nil, err end
    local ok, p = pcall(cine.fromTable, t)
    if not ok then return nil, tostring(p) end
    return p
end

function cine.list()
    local out = {}
    for _, file in ipairs(store.list("cine") or {}) do
        local name = file:match("^(.*)%.json$")
        if name then out[#out + 1] = name end
    end
    return out
end

function cine.delete(name) return store.remove("cine", tostring(name) .. ".json") end

-- ═══ воспроизведение ════════════════════════════════════════════════════════════════════════════
local P = { playing = false, paused = false, t = 0, speed = 1, path = nil, loop = false, opts = nil, restore = nil,
        lastFx = nil }

local function applyView(v, lift, once)
    if v.y == nil then v.y = D.ground(v.x, v.z) + (lift or 0) end
    -- кадр за кадром поправка пересчитывается сама; одиночную установку (once) _frame потом дотягивает (D.hold)
    D.apply(v, not once)
end

-- Пост-обработка: запоминаем исходное значение каждого поля при первом касании, возвращаем при выходе.
local FX = { saved = {} }
local function fxApply(values)
    for key in pairs(values) do
        if FX.saved[key] == nil then
            local ok, v = pcall(D.fxRead, key)
            if ok and v ~= nil then FX.saved[key] = v end
        end
    end
    return pcall(D.fxSet, values)
end
local function fxRestore()
    local saved = FX.saved
    FX.saved = {}
    if next(saved) ~= nil then pcall(D.fxSet, saved) end
end
local function fxForget() FX.saved = {} end

local function applyFx(fx)
    if not fx then return end
    local changed = false
    P.lastFx = P.lastFx or {}
    for name, value in pairs(fx) do
        if P.lastFx[name] == nil or abs(P.lastFx[name] - value) > 1e-4 then changed = true end
    end
    if not changed then return end
    for name, value in pairs(fx) do P.lastFx[name] = value end
    local ok, err = fxApply(fx)
    if not ok then report("warn", "fx not applied: " .. tostring(err)) end
end

local overlay -- ниже

function cine.play(p, opts)
    if type(p) == "string" then
        p = paths[p] or cine.load(p)
        if not p then error("cine.play: unknown path", 2) end
    end
    if type(p) ~= "table" or not p.sample then error("cine.play: pass a path (cine.path(...)) or its name", 2) end
    if #p.keys < 2 then error("cine.play: a path needs at least 2 points", 2) end
    if not D.inGame() then error("cine.play: no active match", 2) end
    opts = opts or {}
    cine.director.stop()
    D.hold = nil
    local from = D.read()
    P.playing, P.paused, P.t = true, false, number(opts.from, "from", 0)
    P.speed = clamp(number(opts.speed, "speed", 1), 0.05, 8)
    P.path, P.loop, P.opts = p, opts.loop and true or false, opts
    P.restore = (opts.restore ~= false) and { view = from } or nil
    P.lastFx = nil
    if opts.letterbox then cine.letterbox(true) end
    if opts.fadeIn then cine.fade("clear", opts.fadeIn, 1) end
    emit("play", p.name, p:duration())
    local v = p:sample(P.t)
    if v then applyView(v, p.lift) applyFx(v.fx) end
end

local function endPlayback(reason)
    if not P.playing then return end
    local o = P.opts or {}
    P.playing = false
    if P.restore and reason ~= "keep" then
        if P.restore.view then pcall(D.apply, P.restore.view) end
        fxRestore()
    else
        fxForget() -- вид и пост-обработка остаются как есть
    end
    P.restore, P.lastFx = nil, nil
    if o.letterbox then cine.letterbox(false) end
    emit(reason == "end" and "end" or "stop", P.path and P.path.name)
    if reason == "end" and type(o.onEnd) == "function" then
        local ok, err = pcall(o.onEnd)
        if not ok then report("error", "onEnd: " .. tostring(err)) end
    end
end

function cine.stop(keepView) endPlayback(keepView and "keep" or "stop") end
function cine.pause(on) if P.playing then P.paused = on ~= false end end
function cine.speed(v) if v ~= nil then P.speed = clamp(number(v, "speed"), 0.05, 8) end return P.speed end
function cine.seek(t)
    if not P.playing then return false end
    P.t = clamp(number(t, "t"), 0, P.path:duration())
    local v = P.path:sample(P.t)
    if v then applyView(v, P.path.lift) applyFx(v.fx) end
    emit("seek", P.t)
    return true
end
function cine.playing() return P.playing end
function cine.state()
    return { playing = P.playing, paused = P.paused, t = P.t, speed = P.speed, loop = P.loop,
             path = P.path and P.path.name, duration = P.path and P.path:duration() or 0 }
end

-- Показать вид пути в момент t без запуска (скраббинг в окне управления).
function cine.preview(p, t)
    if type(p) == "string" then p = paths[p] end
    local v = p and p:sample(number(t, "t"))
    if v then applyView(v, p.lift, true) applyFx(v.fx) return true end
    return false
end

-- ═══ полосы, затемнение, титры ═══════════════════════════════════════════════════════════════════
overlay = { bars = 0, barsTarget = 0, barsRate = 0, fade = 0, fadeTarget = 0, fadeRate = 0, fadeColor = "black",
            title = nil, titleT = 0, hidden = false, dirty = true, lastEmit = -1 }
cine.overlay = overlay

local function slew(cur, target, rate, dt)
    if cur < target then return min(target, cur + rate * dt) end
    return max(target, cur - rate * dt)
end

-- Киношные полосы: on = true — раскрыть до ratio (доля высоты экрана на каждую полосу, по умолчанию 0.11 ≈ 2.39:1).
function cine.letterbox(on, ratio, seconds)
    overlay.barsTarget = on and clamp(number(ratio, "ratio", 0.11), 0, 0.3) or 0
    overlay.barsRate = abs(overlay.barsTarget - overlay.bars) / max(0.05, number(seconds, "seconds", 0.8))
    overlay.dirty = true
end

-- Затемнение: to = "black" (затемнить) | "white" | "clear" (убрать); seconds — длительность; start — начальная плотность.
function cine.fade(to, seconds, from)
    if to ~= "black" and to ~= "white" and to ~= "clear" then error("cine.fade: 'black', 'white' or 'clear'", 2) end
    if to ~= "clear" then overlay.fadeColor = to end
    if from ~= nil then overlay.fade = clamp(number(from, "from"), 0, 1) end
    overlay.fadeTarget = to == "clear" and 0 or 1
    overlay.fadeRate = abs(overlay.fadeTarget - overlay.fade) / max(0.05, number(seconds, "seconds", 1))
    overlay.dirty = true
end

-- Титр: text крупно, sub мельче; держится seconds, плавно появляется и гаснет.
function cine.title(text, sub, seconds)
    overlay.title = { text = tostring(text or ""), sub = sub and tostring(sub) or nil, seconds = number(seconds, "seconds", 4) }
    overlay.titleT = 0
    overlay.dirty = true
end

-- Спрятать окно управления и всё лишнее на время съёмки (слушатель overlay решает, что именно).
function cine.hideUi(on) overlay.hidden = on ~= false overlay.dirty = true end

local function overlayState()
    local alpha = 0
    if overlay.title then
        local t, T = overlay.titleT, overlay.title.seconds
        alpha = clamp(min(t / 0.6, (T - t) / 0.8, 1), 0, 1)
    end
    return { bars = overlay.bars, fade = overlay.fade, fadeColor = overlay.fadeColor, hidden = overlay.hidden,
             title = overlay.title and { text = overlay.title.text, sub = overlay.title.sub, alpha = alpha } or nil }
end
cine.overlayState = overlayState

local function stepOverlay(dt, clock)
    local before = overlay.bars + overlay.fade * 3
    overlay.bars = slew(overlay.bars, overlay.barsTarget, overlay.barsRate, dt)
    overlay.fade = slew(overlay.fade, overlay.fadeTarget, overlay.fadeRate, dt)
    if overlay.title then
        overlay.titleT = overlay.titleT + dt
        if overlay.titleT >= overlay.title.seconds then overlay.title = nil overlay.dirty = true end
        overlay.dirty = true
    end
    if before ~= overlay.bars + overlay.fade * 3 then overlay.dirty = true end
    if overlay.dirty and clock - overlay.lastEmit >= 1 / 30 then
        overlay.dirty = false
        overlay.lastEmit = clock
        emit("overlay", overlayState())
    end
end

-- ═══ замедление времени ═════════════════════════════════════════════════════════════════════════
local SM = { active = false, from = 1, target = 1, t = 0, total = 0, ramp = 0.3, prev = nil }

function cine.slowmo(factor, seconds, ramp)
    if D.mode() ~= "offline" then return false, "slow-motion works only in single-player (it changes the speed of the whole match)" end
    if not D.inGame() then return false, "no active match" end
    factor = clamp(number(factor, "factor"), 0.05, 1)
    seconds = max(0.1, number(seconds, "seconds", 2))
    if not SM.active then SM.prev = D.timeFactor() end
    SM.active, SM.target, SM.t, SM.total, SM.ramp = true, factor, 0, seconds, clamp(number(ramp, "ramp", 0.3), 0.05, seconds / 2)
    return true
end

function cine.slowmoActive() return SM.active end

local function stepSlowmo(dt)
    if not SM.active then return end
    SM.t = SM.t + dt
    local f
    if SM.t < SM.ramp then
        f = SM.prev + (SM.target - SM.prev) * (SM.t / SM.ramp)
    elseif SM.t > SM.total - SM.ramp then
        f = SM.target + (SM.prev - SM.target) * clamp((SM.t - (SM.total - SM.ramp)) / SM.ramp, 0, 1)
    else
        f = SM.target
    end
    if SM.t >= SM.total then f = SM.prev SM.active = false end
    pcall(D.setTimeFactor, f)
end

-- ═══ режиссёр ═══════════════════════════════════════════════════════════════════════════════════
cine.director = {}
local DR = { startDist = 120, on = false, style = "battle", opts = nil, samples = {}, budget = 20, view = nil, want = nil, focus = nil,
             focusSince = 0, lastActivity = 0, yieldUntil = 0, applied = nil, think = 0, subs = {}, clock = 0,
             follow = nil, followLost = 0, yaw = 0 }

local CELL = 45          -- размер клетки, по которой считается «где бой»
local FAR = CELL * 1.5   -- ближе этого расстояния новый очаг считается тем же боем

local function shallow(t)
    local c = {}
    for k, v in pairs(t) do c[k] = v end
    return c
end

local function angdiff(a, b)
    local d = (a - b) % TAU
    if d > math.pi then d = d - TAU end
    return d
end

-- Событие боя -> точка. Не больше ~20 замеров в секунду: в большом бою урон идёт тысячами, а нужна лишь картина.
local function recordSample(h, w)
    if DR.budget < 1 then return end
    local x, _, z = D.pos(h)
    if not x then return end
    DR.budget = DR.budget - 1
    DR.samples[#DR.samples + 1] = { x = x, z = z, w = w, t = DR.clock }
    if #DR.samples > 400 then table.remove(DR.samples, 1) end
end

local function subscribeDirector()
    if #DR.subs > 0 then return end
    local ev = rawget(_ENV, "events")
    if type(ev) ~= "table" or type(ev.on) ~= "function" then return end
    DR.subs[#DR.subs + 1] = ev.on("unit.damage", function(_, attacker, target)
        if DR.on and DR.style == "battle" then recordSample(target, 1) end
    end)
    DR.subs[#DR.subs + 1] = ev.on("unit.death", function(_, h)
        if DR.on and DR.style == "battle" then recordSample(h, 4) end
    end)
end

local MAX_AGE, HALF = 8, 4   -- замер живёт 8 с; вес падает в e раз за 4 с

local function weightOf(s) return s.w * exp(-(DR.clock - s.t) / HALF) end

local function weightNear(x, z, radius)
    local sum, r2 = 0, radius * radius
    for _, s in ipairs(DR.samples) do
        if (s.x - x) ^ 2 + (s.z - z) ^ 2 <= r2 then sum = sum + weightOf(s) end
    end
    return sum
end

-- Самый «горячий» очаг боя: { x, z, weight, spread } или nil.
local function hotspot()
    local kept = {}
    for _, s in ipairs(DR.samples) do
        if DR.clock - s.t <= MAX_AGE then kept[#kept + 1] = s end
    end
    DR.samples = kept
    local cells, keys = {}, {}
    for _, s in ipairs(kept) do
        local key = floor(s.x / CELL) * 100003 + floor(s.z / CELL)
        local c = cells[key]
        if not c then
            c = { w = 0, x = floor(s.x / CELL) * CELL + CELL / 2, z = floor(s.z / CELL) * CELL + CELL / 2 }
            cells[key] = c
            keys[#keys + 1] = key
        end
        c.w = c.w + weightOf(s)
    end
    table.sort(keys) -- порядок не зависит от обхода pairs: при равенстве всегда побеждает одна и та же клетка
    local best
    for _, key in ipairs(keys) do
        if not best or cells[key].w > best.w then best = cells[key] end
    end
    if not best then return nil end
    -- центр и разброс считаем по замерам рядом с лучшей клеткой
    local sx, sz, sw = 0, 0, 0
    for _, s in ipairs(kept) do
        if sqrt((s.x - best.x) ^ 2 + (s.z - best.z) ^ 2) <= CELL * 1.6 then
            local w = weightOf(s)
            sx, sz, sw = sx + s.x * w, sz + s.z * w, sw + w
        end
    end
    if sw <= 0 then return nil end
    local fx, fz = sx / sw, sz / sw
    local spread, n = 0, 0
    for _, s in ipairs(kept) do
        local d2 = (s.x - fx) ^ 2 + (s.z - fz) ^ 2
        if d2 <= (CELL * 2) ^ 2 then spread, n = spread + d2, n + 1 end
    end
    return { x = fx, z = fz, weight = best.w, spread = n > 0 and sqrt(spread / n) or 0 }
end

function cine.director.start(opts)
    if not D.inGame() then error("cine.director.start: no active match", 2) end
    if cine.photo.active() then error("cine.director.start: photo mode is on", 2) end
    opts = opts or {}
    local style = opts.style or "battle"
    if style ~= "battle" and style ~= "follow" and style ~= "orbit" then
        error("cine.director.start: style must be 'battle', 'follow' or 'orbit'", 2)
    end
    cine.stop(true)
    D.hold = nil
    DR.on, DR.style, DR.opts = true, style, opts
    DR.samples, DR.focus, DR.focusSince, DR.lastActivity = {}, nil, 0, DR.clock
    DR.view = D.read()
    DR.want = DR.view and { x = DR.view.x, z = DR.view.z, yaw = DR.view.yaw, pitch = DR.view.pitch, dist = DR.view.dist } or nil
    DR.applied, DR.yieldUntil, DR.follow, DR.followLost = nil, 0, opts.target, 0
    DR.yaw = DR.view and DR.view.yaw or 0
    DR.startDist = DR.view and DR.view.dist or 120 -- расстояния по умолчанию считаем от того масштаба, к которому привык игрок
    if style == "battle" then subscribeDirector() end
    emit("director", true, style)
end

function cine.director.stop()
    if not DR.on then return end
    DR.on = false
    emit("director", false, DR.style)
end

function cine.director.active() return DR.on, DR.style end
function cine.director.focus() return DR.focus end

local function dampTo(cur, want, tau, dt) return cur + (want - cur) * (1 - exp(-dt / tau)) end

local function stepDirector(dt)
    if not DR.on then return end
    DR.clock = DR.clock + dt
    DR.budget = min(20, DR.budget + dt * 20)
    local o = DR.opts or {}
    local actual = D.readRaw() -- сырое состояние: оно меняется сразу после установки, в отличие от середины экрана
    if not actual then return end

    -- Игрок двинул камеру сам — уступаем. Сравниваем с тем, что прочитали сразу после своей установки (а не с тем,
    -- что просили): так не мешает то, что движок сам ограничил расстояние или наклон.
    local a = DR.applied
    if a and o.yieldToUser ~= false then
        if sqrt((actual.x - a.x) ^ 2 + (actual.z - a.z) ^ 2) > 0.3 or abs(actual.dist - a.dist) > 0.3
           or abs(angdiff(actual.yaw, a.yaw)) > 0.01 or abs(actual.pitch - a.pitch) > 0.01 then
            DR.yieldUntil = DR.clock + (o.yieldFor or 6)
        end
    end
    if DR.clock < DR.yieldUntil then
        DR.view, DR.applied = D.read() or actual, nil
        return
    end
    if not DR.applied then DR.view = D.read() or actual end
    local want = DR.want or { x = DR.view.x, z = DR.view.z, yaw = DR.view.yaw, pitch = DR.view.pitch, dist = DR.view.dist }
    DR.want = want

    DR.think = DR.think - dt
    if DR.style == "battle" then
        if DR.think <= 0 then
            DR.think = 0.25
            local h = hotspot()
            if h then
                DR.lastActivity = DR.clock
                if not DR.focus then
                    DR.focus, DR.focusSince = h, DR.clock
                elseif sqrt((h.x - DR.focus.x) ^ 2 + (h.z - DR.focus.z) ^ 2) <= FAR then
                    DR.focus = h -- тот же бой: ведём камеру вслед за ним
                else
                    -- другой бой: уходим, только если он явно жарче или мы здесь уже достаточно задержались
                    local cur = weightNear(DR.focus.x, DR.focus.z, FAR)
                    if (DR.clock - DR.focusSince >= (o.minDwell or 4) and h.weight > cur * 0.8) or h.weight > cur * 2 + 1 then
                        DR.focus, DR.focusSince = h, DR.clock
                    end
                end
            elseif DR.focus and DR.clock - DR.lastActivity > (o.idleHold or 6) then
                DR.focus = nil -- боя нет: остаёмся где стоим
            end
        end
        if DR.focus then
            want.x, want.z = DR.focus.x, DR.focus.z
            want.dist = clamp(DR.startDist * 0.9 + DR.focus.spread * 1.2, o.minDist or DR.startDist * 0.6, o.maxDist or DR.startDist * 1.8)
            want.pitch = o.pitch or 0.75
            DR.yaw = DR.yaw + (o.orbit or 0.05) * dt
            want.yaw = DR.yaw
        end
    elseif DR.style == "follow" then
        if DR.follow == nil then DR.follow = D.selected()[1] end
        local target = DR.follow
        if target then
            local x, _, z = D.pos(target)
            if x then
                want.x, want.z = x, z
                want.dist = o.dist or DR.startDist
                want.pitch = o.pitch or 0.6
                DR.yaw = DR.yaw + (o.orbit or 0.08) * dt
                want.yaw = DR.yaw
                DR.followLost = 0
            else
                DR.followLost = DR.followLost + dt
                if DR.followLost > (o.lostAfter or 2.5) then
                    DR.follow = nil
                    emit("director", "lost", "follow")
                    if o.onLost == "battle" then
                        DR.style = "battle"
                        subscribeDirector()
                    else
                        cine.director.stop()
                        return
                    end
                end
            end
        end
    else -- orbit
        want.x, want.z = o.x or want.x, o.z or want.z
        want.dist = o.dist or want.dist
        want.pitch = o.pitch or want.pitch
        DR.yaw = DR.yaw + (o.speed or 0.12) * dt
        want.yaw = DR.yaw
    end

    -- плавное движение к желаемому виду; yaw — кратчайшим путём
    local v = DR.view
    local tau = o.smooth or 1.3
    local nv = {
        x = dampTo(v.x, want.x, tau, dt), z = dampTo(v.z, want.z, tau, dt),
        yaw = v.yaw + angdiff(want.yaw, v.yaw) * (1 - exp(-dt / (tau * 0.7))),
        pitch = dampTo(v.pitch, want.pitch, tau * 1.2, dt), dist = dampTo(v.dist, want.dist, tau * 1.5, dt),
    }
    nv.y = D.ground(nv.x, nv.z) + (o.lift or 0)
    DR.view = nv
    D.apply(nv, true)
    DR.applied = D.readRaw() or nv
end

-- ═══ килкам ═════════════════════════════════════════════════════════════════════════════════════
-- Гибель выделенного юнита -> короткий облёт места гибели (и замедление, если игра одиночная).
local KC = { on = false, opts = nil, sub = nil, sel = {}, selT = 0 }

local function killcamPlaying() return P.playing and P.path and P.path.name == "killcam" end

local function startKillcam(x, z)
    local o = KC.opts
    local from = D.read() or { x = x, z = z, yaw = 0, pitch = 0.8, dist = 90 }
    local seconds = max(1, o.seconds or 3.5)
    local dist = o.dist or max(25, from.dist * 0.75) -- ближе обычного, но не вплотную
    local p = newPath("killcam", { tension = 0 }) -- без перелёта: камера останавливается ровно у места гибели
    p:insert(0, { x = from.x, z = from.z, yaw = from.yaw, pitch = from.pitch, dist = from.dist })
    p:insert(seconds * 0.35, { x = x, z = z, yaw = from.yaw + 0.6, pitch = 0.55, dist = dist })
    p:insert(seconds, { x = x, z = z, yaw = from.yaw + 1.9, pitch = 0.45, dist = dist * 1.15 })
    local resume = DR.on and { style = DR.style, opts = DR.opts } or nil
    cine.director.stop()
    cine.play(p, { restore = true, letterbox = o.letterbox ~= false, onEnd = function()
        if resume and o.resumeDirector ~= false then
            local c = shallow(resume.opts or {})
            c.style = resume.style
            local ok, err = pcall(cine.director.start, c)
            if not ok then report("warn", "director not resumed: " .. tostring(err)) end
        end
    end })
    if o.slowmo then cine.slowmo(o.slowmo, seconds) end
    emit("killcam", x, z)
end

-- Включить килкам. opts: seconds (3.5), dist (38), slowmo (множитель скорости, только offline), letterbox (true),
-- filter = function(handle, base) -> bool (по умолчанию — выделенные игроком юниты), resumeDirector (true).
function cine.killcam(opts)
    if opts == false then
        KC.on = false
        return
    end
    opts = opts or {}
    if opts.filter ~= nil and type(opts.filter) ~= "function" then error("cine.killcam: filter must be a function", 2) end
    KC.on, KC.opts, KC.selT = true, opts, 0
    if KC.sub then return end
    local ev = rawget(_ENV, "events")
    if type(ev) ~= "table" or type(ev.on) ~= "function" then return end
    KC.sub = ev.on("unit.death", function(_, h, base)
        if not KC.on or killcamPlaying() or not D.inGame() or cine.photo.active() then return end
        local hit
        if KC.opts.filter then
            local ok, v = pcall(KC.opts.filter, h, base)
            hit = ok and v
        else
            -- в момент события юнит уже может выпасть из выделения, поэтому смотрим и на недавний снимок выделения
            hit = KC.sel[h]
            if not hit then
                for _, s in ipairs(D.selected()) do if s == h then hit = true end end
            end
        end
        if not hit then return end
        local x, _, z = D.pos(h)
        if not x then return end
        local ok, err = pcall(startKillcam, x, z)
        if not ok then report("warn", "killcam: " .. tostring(err)) end
    end)
end

local function stepKillcam(dt)
    if not KC.on or KC.opts.filter then return end
    KC.selT = KC.selT - dt
    if KC.selT > 0 then return end
    KC.selT = 0.25
    local set = {}
    for _, h in ipairs(D.selected()) do set[h] = true end
    KC.sel = set
end

-- ═══ фоторежим ══════════════════════════════════════════════════════════════════════════════════
cine.photo = {}
local PH = { on = false, speedBefore = nil }

function cine.photo.enter(opts)
    if PH.on then return true end
    if not D.inGame() then error("cine.photo.enter: no active match", 2) end
    opts = opts or {}
    cine.director.stop()
    cine.stop(true)
    fxForget()
    PH.on = true
    PH.speedBefore = nil
    if opts.pause ~= false and D.mode() == "offline" then
        PH.speedBefore = D.timeFactor()
        pcall(D.setTimeFactor, 0)
    end
    cine.hideUi(opts.hideUi ~= false)
    emit("photo", true)
    return true
end

function cine.photo.look(values)
    if not PH.on then error("cine.photo.look: call cine.photo.enter() first", 2) end
    if type(values) ~= "table" then error("cine.photo.look: pass { saturation = 1.2, bloom = 0.1, ... }", 2) end
    local ok, err = fxApply(values)
    if not ok then return false, tostring(err) end
    return true
end

-- Снимок экрана в modloader/data/shots/<name>.bmp. Возвращает путь.
function cine.photo.shot(name)
    if type(name) ~= "string" or not name:match("^[%w_%-]+$") then error("cine.photo.shot: name is letters, digits, _ and -", 2) end
    local path, err = store.path("shots", name .. ".bmp")
    if not path then error("cine.photo.shot: " .. tostring(err), 2) end
    local w, h = D.screen()
    D.capture(path, w, h)
    emit("shot", path)
    return path
end

function cine.photo.exit()
    if not PH.on then return end
    PH.on = false
    fxRestore()
    if PH.speedBefore then pcall(D.setTimeFactor, PH.speedBefore) end
    PH.speedBefore = nil
    cine.hideUi(false)
    emit("photo", false)
end

function cine.photo.active() return PH.on end

-- ═══ покадровый шаг (зовёт C++ каждый кадр) ═════════════════════════════════════════════════════
local clockNow = 0
local frameHooks, nextHook = {}, 0

-- Покадровый крючок для надстроек (окно cinestudio разбирает через него почту страницы): fn(dt, clock) каждый кадр,
-- в том числе в меню и на паузе. Ошибка в крючке пишется в журнал один раз, и крючок снимается.
function cine.onFrame(fn)
    if type(fn) ~= "function" then error("cine.onFrame: pass a function", 2) end
    nextHook = nextHook + 1
    frameHooks[nextHook] = fn
    return nextHook
end
function cine.offFrame(id) frameHooks[id] = nil end

function cine._frame(dt)
    dt = clamp(dt or 0, 0, 0.25)
    clockNow = clockNow + dt
    if next(frameHooks) ~= nil then
        local ids = {}
        for id in pairs(frameHooks) do ids[#ids + 1] = id end
        table.sort(ids)
        for _, id in ipairs(ids) do
            local ok, err = pcall(frameHooks[id], dt, clockNow)
            if not ok then
                frameHooks[id] = nil
                report("error", "onFrame hook removed: " .. tostring(err))
            end
        end
    end
    if not D.inGame() then
        D.hold = nil
        if P.playing then endPlayback("stop") end
        if DR.on then cine.director.stop() end
        if PH.on then cine.photo.exit() end
        if SM.active then
            SM.active = false
            pcall(D.setTimeFactor, SM.prev) -- замедление не должно пережить партию
        end
        stepOverlay(dt, clockNow)
        return
    end
    if P.playing and not P.paused then
        P.t = P.t + dt * P.speed
        local dur = P.path:duration()
        if P.t >= dur then
            if P.loop then
                P.t = P.t - dur
            else
                P.t = dur
                local v = P.path:sample(P.t)
                if v then applyView(v, P.path.lift) applyFx(v.fx) end
                endPlayback("end")
            end
        end
        if P.playing then
            local v = P.path:sample(P.t)
            if v then applyView(v, P.path.lift) applyFx(v.fx) end
            if P.opts and type(P.opts.onFrame) == "function" then
                local ok, err = pcall(P.opts.onFrame, P.t, v)
                if not ok then report("error", "onFrame: " .. tostring(err)) end
            end
            -- затемнение в конце, если просили
            if P.opts and P.opts.fadeOut and not P.loop and dur - P.t <= P.opts.fadeOut and overlay.fadeTarget == 0 then
                cine.fade("black", P.opts.fadeOut)
            end
        end
    end
    local hold = D.hold
    if hold then -- одиночная установка вида (preview, возврат) дотягивается несколько кадров: середина экрана берётся из прошлого кадра
        D.hold = nil
        if not P.playing and not DR.on then
            -- дотягиваем, пока середина экрана не сойдётся с заказанной (не дольше 40 кадров)
            local cur, want = D.read(), hold.v
            local done = cur and sqrt((cur.x - want.x) ^ 2 + (cur.z - want.z) ^ 2) < 0.2
                and abs(cur.dist - want.dist) < want.dist * 0.003 and abs(cur.pitch - want.pitch) < 0.003
                and abs(angdiff(cur.yaw, want.yaw)) < 0.003
            if not done then
                pcall(D.apply, want, true)
                if hold.n > 1 then D.hold = { v = want, n = hold.n - 1 } end
            end
        end
    end
    stepKillcam(dt)
    stepDirector(dt)
    stepSlowmo(dt)
    stepOverlay(dt, clockNow)
end
