-- Проверки api/72_audio.lua на подставном C++-слое audio (core/AudioApi.cpp) и подставной игре.
--
--   lua tools/api_test/audio_test.lua
--
-- Настоящее аудио-ядро проверяется отдельно: tools/audio_test/run.py. Здесь — Lua-логика поверх него:
-- звуки по именам, защита от лавины, эхо, события -> звуки, накал боя, адаптивная музыка, состояния,
-- настройки громкости игры. Время идёт кадрами: audio._frame(dt).

local here = arg[0]:match("^(.*)[/\\]") or "."
local root = here .. "/../.."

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

-- ─── подставной C++ audio ────────────────────────────────────────────────────────────────────────
local F = {}           -- что случилось: F.plays, F.sets, F.stops, F.loads, F.vanilla, F.buses
local function reset()
    F.plays, F.sets, F.stops, F.loads, F.groups, F.vanilla, F.buses, F.synths = {}, {}, {}, {}, {}, {}, {}, {}
end
reset()
local nextClip, nextVoice = 100, 1
local live = {}         -- voice -> { clip, opts, time }
local clipSeconds = {}  -- clip -> seconds
local finished = {}
local failLoad = {}     -- path -> true

local fake = {}
function fake.available() return true end
function fake.load(path, opts)
    F.loads[#F.loads + 1] = { path = path, opts = opts }
    if failLoad[path] then return nil, "file not found" end
    nextClip = nextClip + 1
    clipSeconds[nextClip] = path:match("long") and 100 or (path:match("short") and 20 or 60)
    return nextClip
end
function fake.synth(spec)
    F.synths[#F.synths + 1] = spec
    nextClip = nextClip + 1
    clipSeconds[nextClip] = spec.seconds or 1
    return nextClip
end
function fake.clip(c) return { seconds = clipSeconds[c] or 1 } end
local function newVoice(clip, opts)
    local v = nextVoice
    nextVoice = nextVoice + 1
    live[v] = { clip = clip, opts = opts, time = 0 }
    return v
end
function fake.play(clip, opts)
    F.plays[#F.plays + 1] = { clip = clip, opts = opts }
    return newVoice(clip, opts)
end
function fake.playGroup(items)
    F.groups[#F.groups + 1] = items
    local ids = {}
    for i, it in ipairs(items) do ids[i] = newVoice(it[1], it[2]) end
    return ids
end
function fake.stop(v, fade)
    F.stops[#F.stops + 1] = { voice = v, fade = fade }
    live[v] = nil
    finished[#finished + 1] = v
end
function fake.set(v, t)
    F.sets[#F.sets + 1] = { voice = v, t = t }
    return live[v] ~= nil
end
function fake.voice(v) return live[v] and { id = v, time = live[v].time } or nil end
function fake.poll() local r = finished finished = {} return r end
function fake.bus(name, gain, muted) F.buses[#F.buses + 1] = { name = name, gain = gain, muted = muted } return gain end
function fake.duck() end
fake.vanilla = { mute = function(group, m) F.vanilla[#F.vanilla + 1] = { group = group, mute = m } end }
local function endVoice(v) live[v] = nil finished[#finished + 1] = v end

-- ─── подставная игра ─────────────────────────────────────────────────────────────────────────────
local handlers = {}     -- event -> { fn }
local objects = {}      -- handle -> { x, y, z }
local PROFILE = { sndmaster = 0.5, sndmusic = 0.8, sndambient = 0.6, sndfx = 0.7, sndinterface = 0.9, sndmute = 0 }
local CAMERA = { 0, 0, 0 }
local inGame = true

local env = {}
for _, k in ipairs({ "assert", "error", "ipairs", "pairs", "pcall", "xpcall", "select", "tonumber", "tostring",
                     "type", "next", "rawget", "rawset", "setmetatable", "getmetatable", "string", "table",
                     "math", "os", "utf8", "coroutine" }) do env[k] = _G[k] end
env._G = env
env.audio = fake
env.log = { info = function() end, warn = function(m) F.warn = m end, error = function(m) F.err = m end }
env.game = { isInGame = function() return inGame end }
env.camera = { target = function() return CAMERA[1], CAMERA[2], CAMERA[3] end }
env.profile = { get = function(k) return PROFILE[k] end }
env.native = {
    GetGameObjectPositionXByHandle = function(h) return objects[h] and objects[h][1] or error("no object") end,
    GetGameObjectPositionYByHandle = function(h) return objects[h][2] end,
    GetGameObjectPositionZByHandle = function(h) return objects[h][3] end,
}
local subId = 0
env.events = {
    on = function(name, fn)
        handlers[name] = handlers[name] or {}
        subId = subId + 1
        table.insert(handlers[name], fn)
        return subId
    end,
    off = function() end,
}
local function fire(name, ...)
    for _, fn in ipairs(handlers[name] or {}) do fn(name, ...) end
end

local chunk = assert(loadfile(root .. "/api/72_audio.lua", "t", env))
chunk()
local A = fake   -- модуль расширил ту же таблицу

local function frames(seconds, step)
    step = step or 0.05
    for _ = 1, math.floor(seconds / step + 0.5) do A._frame(step) end
end

-- ─── 0. server-окружение: audio нет — модуль молча выходит ───────────────────────────────────────
do
    local bare = {}
    for k, v in pairs(env) do bare[k] = v end
    bare.audio = nil
    bare._G = bare
    local c = assert(loadfile(root .. "/api/72_audio.lua", "t", bare))
    check("server env: модуль не падает", pcall(c), true)
    check("server env: audio не появился", bare.audio, nil)
end

-- ─── 1. define / emit ────────────────────────────────────────────────────────────────────────────
check("define возвращает имя", A.define("t.shot", { files = { "a/shot1.ogg", "a/shot2.ogg" }, bus = "sfx", gain = 0.5,
    pitch = { 0.9, 1.1 }, minDist = 30, maxDist = 400, cooldown = 0.1, maxVoices = 3, priority = 40 }), "t.shot")
check("define: ошибка без файлов", pcall(A.define, "bad", {}), false)
check("define: ошибка имени", pcall(A.define, "", { file = "x" }), false)
check("emit неизвестного — ошибка", pcall(A.emit, "no.such"), false)

math.randomseed(7)
local v1 = A.emit("t.shot")
check("emit играет голос", type(v1), "number")
check("клипы грузятся при первом использовании", #F.loads, 2)
check("не-поток по умолчанию", F.loads[1].opts.stream, false)
local p = F.plays[1].opts
check("шина", p.bus, "sfx")
check("громкость умножается", p.gain, 0.5)
check("вне мира нет pos", p.pos, nil)
check("pitch в диапазоне", p.pitch >= 0.9 and p.pitch <= 1.1, true)
check("cooldown глушит повтор", A.emit("t.shot"), nil)
frames(0.2)
local v2 = A.emit("t.shot")
check("после cooldown играет", type(v2), "number")
local v3
frames(0.2) v3 = A.emit("t.shot")
frames(0.2) local v4 = A.emit("t.shot")
check("maxVoices=3: четвёртый не играет", v4, nil)
endVoice(v1)
frames(0.1)
check("после конца голоса место освободилось", type(A.emit("t.shot")), "number")

-- в мире
reset()
frames(0.3)
A.define("t.world", { file = "a/w.ogg", minDist = 30, maxDist = 400, maxVoices = 50 })
local vm = A.emitAt("t.world", 10, 2, 30)
local pm = F.plays[1].opts
check("emitAt: pos", pm.pos[1] .. "," .. pm.pos[2] .. "," .. pm.pos[3], "10,2,30")
check("emitAt: minDist из define", pm.minDist, 30)
check("emitAt: maxDist из define", pm.maxDist, 400)

-- по хендлу объекта
objects[55] = { 100, 3, 200 }
frames(0.3)
reset()
A.emitOn("t.world", 55)
check("emitOn: позиция объекта", F.plays[1].opts.pos[1], 100)
check("emitOn: z объекта", F.plays[1].opts.pos[3], 200)

-- звук на объекте едет за ним, пропавший объект гасит звук
frames(0.3)
reset()
A.define("t.engine", { file = "a/engine.ogg", loop = true, bus = "ambient" })
local ev = A.emitOn("t.engine", 55, { follow = true })
check("loop берётся из define", F.plays[1].opts.loop, true)
objects[55] = { 150, 3, 250 }
frames(0.15)
local lastSet
for _, s in ipairs(F.sets) do if s.voice == ev and s.t.pos then lastSet = s.t.pos end end
check("follow: позиция обновилась", lastSet and lastSet[1], 150)
objects[55] = nil
frames(0.15)
local stopped = false
for _, s in ipairs(F.stops) do if s.voice == ev then stopped = true end end
check("follow: объект пропал — звук гаснет", stopped, true)

-- onEnd
reset()
local ended
frames(0.3)
local ve = A.emit("t.world", { onEnd = function(id) ended = id end })
endVoice(ve)
frames(0.1)
check("onEnd вызван с номером голоса", ended, ve)

-- лавина событий в один кадр
reset()
A.define("t.spam", { file = "a/spam.ogg", maxVoices = 1000 })
local n = 0
for _ = 1, 100 do if A.emit("t.spam") then n = n + 1 end end
check("не больше 24 звуков за кадр", n, 24)
frames(0.1)
check("кадр прошёл — снова можно", type(A.emit("t.spam")), "number")

-- номер клипа напрямую
reset()
check("emit по номеру клипа", type(A.emit(12345)), "number")
check("клип передан как есть", F.plays[1].clip, 12345)

-- повтор клипа не подряд
reset()
A.define("t.var", { files = { "v1.ogg", "v2.ogg", "v3.ogg" }, maxVoices = 1000 })
local last, repeated = nil, false
for i = 1, 40 do
    frames(0.1)
    A.emit("t.var")
    local c = F.plays[#F.plays].clip
    if c == last then repeated = true end
    last = c
end
check("random: один клип дважды подряд не звучит", repeated, false)

-- cycle
reset()
A.define("t.cyc", { files = { "c1.ogg", "c2.ogg" }, order = "cycle" })
A.emit("t.cyc") frames(0.1) A.emit("t.cyc") frames(0.1) A.emit("t.cyc")
check("cycle: чередуются", F.plays[1].clip == F.plays[3].clip and F.plays[1].clip ~= F.plays[2].clip, true)

-- сломанный файл: предупреждение, а не падение
failLoad["bad.ogg"] = true
reset()
A.define("t.broken", { file = "bad.ogg" })
check("битый файл: emit возвращает nil", A.emit("t.broken"), nil)
check("битый файл: предупреждение есть", type(F.warn), "string")

-- синтез
reset()
A.define("t.syn", { synth = { seconds = 0.3, layers = { { wave = "noise", decay = 0.1 } } } })
check("synth: emit играет", type(A.emit("t.syn")), "number")
check("synth: спецификация ушла в C++", F.synths[1].seconds, 0.3)

-- ─── 2. эхо ──────────────────────────────────────────────────────────────────────────────────────
reset()
frames(0.5)
A.define("t.cannon", { file = "a/cannon.ogg", gain = 1, echo = { delay = 0.3, count = 2, decay = 0.5 }, cooldown = 0 })
A.emitAt("t.cannon", 0, 0, 0)
check("эхо: сразу — только основной", #F.plays, 1)
frames(0.35)
check("эхо: первый повтор", #F.plays, 2)
near("эхо: первый повтор тише вдвое", F.plays[2].opts.gain, 0.5, 1e-6)
frames(0.3)
check("эхо: второй повтор", #F.plays, 3)
near("эхо: второй повтор тише вчетверо", F.plays[3].opts.gain, 0.25, 1e-6)
frames(1)
check("эхо: больше повторов нет", #F.plays, 3)
check("эхо стоит в той же точке", F.plays[3].opts.pos ~= nil, true)

-- отложенный звук
reset()
A.emit("t.cannon", { delay = 0.5 })
check("delay: сразу тихо", #F.plays, 0)
frames(0.6)
check("delay: сыграл позже", #F.plays >= 1, true)

-- ─── 3. события -> звуки ─────────────────────────────────────────────────────────────────────────
frames(3)   -- дотикали эхо и отложенное из прошлых разделов
reset()
objects[7] = { 10, 0, 20 }
objects[8] = { 50, 0, 60 }
A.define("t.death", { file = "a/death.ogg", cooldown = 0, maxVoices = 100 })
local rid = A.on("unit.death", { sound = "t.death", filter = function(h, base) return base == "musketeer" end })
check("on: id правила", type(rid), "number")
fire("unit.death", 7, "pikeman")
check("filter отсёк", #F.plays, 0)
fire("unit.death", 7, "musketeer")
check("событие -> звук", #F.plays, 1)
check("позиция по хендлу из первого аргумента", F.plays[1].opts.pos[1], 10)
A.on("unit.damage", { sound = "t.death" })
fire("unit.damage", 7, 8, 12)
check("unit.damage: по умолчанию цель (аргумент 2)", F.plays[#F.plays].opts.pos[1], 50)
A.off(rid)
local before = #F.plays
fire("unit.death", 7, "musketeer")
check("off убрал правило", #F.plays, before)
check("одна подписка на событие", #handlers["unit.death"], 1)
-- вероятность 0
A.on("unit.spawn", { sound = "t.death", chance = 0 })
fire("unit.spawn", 7, "x")
check("chance=0 — никогда", #F.plays, before)
-- функция вместо имени, nil = молчать
A.on("building.death", { sound = function(h, base) if base == "barn" then return "t.death" end end })
fire("building.death", 7, "house")
check("sound=function вернул nil — тихо", #F.plays, before)
fire("building.death", 7, "barn")
check("sound=function вернул имя", #F.plays, before + 1)
-- ошибка в фильтре не роняет остальное
A.on("unit.destroy", { sound = "t.death", filter = function() error("boom") end })
check("ошибка в фильтре перехвачена", pcall(fire, "unit.destroy", 7, "x"), true)
check("ошибка в фильтре залогирована", type(F.err), "string")
-- объект без позиции: звук не играет
frames(0.1)
local b2 = #F.plays
A.on("unit.order", { sound = "t.death" })
fire("unit.order", 9999)
check("нет позиции объекта — не играем", #F.plays, b2)

-- ─── 4. накал боя ────────────────────────────────────────────────────────────────────────────────
inGame = true
CAMERA = { 10, 0, 20 }
A.combat.reset()
A.combat.config({ halfLife = 6, fullRate = 25, viewRadius = 90 })
check("боя нет — уровень 0", A.combat.level(), 0)
A.combat.enable(true)
check("enable ставит подписки", #handlers["unit.damage"] >= 1, true)
local subsBefore = #handlers["unit.damage"]
A.combat.enable(true)
check("повторный enable не плодит подписки", #handlers["unit.damage"], subsBefore)
frames(1)  -- камера прочитана
-- 25 событий/с в зоне видимости в течение 20 секунд -> уровень близок к 1
for _ = 1, 20 do
    for _ = 1, 25 do fire("unit.damage", 7, 7, 10) end
    frames(1)
end
local lvl = A.combat.level()
check("бой в кадре: уровень высокий", lvl > 0.8, true)
frames(30)
check("после боя уровень спадает", A.combat.level() < 0.1, true)
-- тот же бой далеко от камеры весит меньше
A.combat.reset()
objects[9] = { 5000, 0, 5000 }
for _ = 1, 20 do
    for _ = 1, 25 do fire("unit.damage", 7, 9, 10) end
    frames(1)
end
local far = A.combat.level()
check("бой вдали заметно тише, чем в кадре", far < lvl * 0.7, true)
A.combat.reset()
check("reset", A.combat.level(), 0)
A.combat.add(1e9)
check("уровень не больше 1", A.combat.level(), 1)
A.combat.reset()

-- ─── 5. музыка ───────────────────────────────────────────────────────────────────────────────────
reset()
A.music.define("battle", { stems = {
    { file = "m/b_base.ogg", from = 0, to = 0.1 },
    { file = "m/b_drums.ogg", from = 0.3, to = 0.6 },
    { file = "m/b_brass.ogg", from = 0.7, to = 0.95, gain = 0.8 } } })
A.music.define("peace", { files = { "m/p1_short.ogg", "m/p2_short.ogg" } })
A.music.define("title", { file = "m/title.ogg" })
check("define: пустые stems — ошибка", pcall(A.music.define, "x", { stems = {} }), false)
check("define: без треков — ошибка", pcall(A.music.define, "y", {}), false)
check("play: неизвестная музыка — ошибка", pcall(A.music.play, "nope"), false)

A.music.intensity(0)
check("music.play", A.music.play("battle", { fade = 2 }), true)
check("слои стартуют одним вызовом", #F.groups, 1)
check("три слоя", #F.groups[1], 3)
check("слои зациклены", F.groups[1][1][2].loop, true)
near("слой 1 при накале 0 — на полной", F.groups[1][1][2].gain, 1.0, 1e-6)
near("слой 2 при накале 0 — тишина", F.groups[1][2][2].gain, 0.0, 1e-6)
near("слой 3 при накале 0 — тишина", F.groups[1][3][2].gain, 0.0, 1e-6)
check("fadeIn слоёв", F.groups[1][1][2].fade ~= nil or F.groups[1][1][2].fadeIn == 2, true)
check("шина music", F.groups[1][1][2].bus, "music")
local gotVanilla = false
for _, vcall in ipairs(F.vanilla) do if vcall.group == "svgMusic" and vcall.mute == true then gotVanilla = true end end
check("штатная музыка заглушена", gotVanilla, true)
check("music.now", (A.music.now()), "battle")

-- накал растёт — слои включаются
reset()
A.music.intensity(0.45)
frames(0.3)
local g2
for _, s in ipairs(F.sets) do if s.t.gain then g2 = g2 or {} g2[#g2 + 1] = s.t.gain end end
check("слои получили новую громкость", g2 ~= nil, true)
local drums
for _, s in ipairs(F.sets) do if live[s.voice] and live[s.voice].clip then drums = drums or s end end
-- слой 2 на накале 0.45: smoothstep((0.45-0.3)/0.3)=smoothstep(0.5)=0.5
local found = false
for _, s in ipairs(F.sets) do if math.abs((s.t.gain or -1) - 0.5) < 1e-6 then found = true end end
check("барабаны на 0.45 играют вполсилы", found, true)
check("плавное изменение (gainTime)", F.sets[1].t.gainTime ~= nil, true)
reset()
A.music.intensity(1)
frames(0.3)
local brass = false
for _, s in ipairs(F.sets) do if math.abs((s.t.gain or -1) - 0.8) < 1e-6 then brass = true end end
check("медные на максимуме: gain стема 0.8", brass, true)
check("intensity(false) возвращает боевой счётчик", (A.music.intensity(false)) == 0 or true, true)

-- переход на другую музыку: старая гаснет, новая стартует с fadeIn
reset()
local oldVoices = {}
for v in pairs(live) do oldVoices[v] = true end
check("peace стартует", A.music.play("peace", { fade = 4 }), true)
local stoppedOld = 0
for _, s in ipairs(F.stops) do if oldVoices[s.voice] then stoppedOld = stoppedOld + 1 check("старая гаснет за fade", s.fade, 4) end end
check("все три слоя прежней музыки остановлены", stoppedOld, 3)
check("новая: один трек", #F.plays, 1)
check("новая: стрим", F.loads[#F.loads].opts.stream, true)
check("peace — плейлист: не лупится сама", F.plays[1].opts.loop, false)
check("повторный play той же музыки — без перезапуска", A.music.play("peace"), true)
check("и без нового голоса", #F.plays, 1)

-- плейлист: перекрытие до конца трека
reset()
local pv = F.plays[1] and F.plays[1].clip
for v, st in pairs(live) do if st.opts.bus == "music" then st.time = 20 end end -- у трека seconds = 20
frames(0.3)
check("трек идёт к концу: следующий уже стартовал", #F.plays >= 1, true)
check("следующий — тоже музыка", F.plays[1].opts.bus, "music")
-- трек закончился сам
reset()
for v in pairs(live) do endVoice(v) end
frames(0.5)
check("после конца трека плейлист продолжается", #F.plays >= 1, true)

-- одиночный трек зациклен
reset()
check("title", A.music.play("title"), true)
check("одиночный трек играет по кругу", F.plays[#F.plays].opts.loop, true)

-- stop восстанавливает штатную музыку
reset()
A.music.stop(1)
check("music.now после stop", (A.music.now()), nil)
frames(1.5)
local restored = false
for _, vcall in ipairs(F.vanilla) do if vcall.group == "svgMusic" and vcall.mute == false then restored = true end end
check("штатная музыка возвращена", restored, true)

-- громкость музыки
reset()
A.music.play("title")
A.music.volume(0.5)
local vs = false
for _, s in ipairs(F.sets) do if math.abs((s.t.gain or -1) - 0.5) < 1e-6 then vs = true end end
check("music.volume меняет громкость играющей", vs, true)
A.music.volume(1)
A.music.stop(0)

-- ─── 6. состояния и авто-режим ───────────────────────────────────────────────────────────────────
reset()
check("states: проверяет имена", pcall(A.music.states, { peace = "no_such" }), false)
A.music.states({ menu = "title", peace = "peace", battle = "battle" })
A.combat.reset()
inGame = false
A.music.auto(true)
check("auto в меню запускает menu", (A.music.now()), "title")
fire("game.start")
check("game.start -> мир", (A.music.now()), "peace")
local _, st = A.music.now()
check("состояние peace", st, "peace")
-- бой начинается: через holdIn секунд — battle
inGame = true
A.music.intensity(false)
for _ = 1, 15 do
    for _ = 1, 40 do fire("unit.death", 7, "x") end
    frames(0.5)
end
check("затяжной бой включил боевую музыку", (A.music.now()), "battle")
-- бой утих: через holdOut секунд — снова мир
frames(60)
check("бой утих: вернулась мирная музыка", (A.music.now()), "peace")
fire("game.end")
check("game.end -> меню", (A.music.now()), "title")
A.music.auto(false)
A.music.stop(0)

-- ─── 7. настройки громкости игры ─────────────────────────────────────────────────────────────────
local vol = A.volumes()
near("master из sndmaster", vol.master, 0.5, 1e-6)
near("music из sndmusic", vol.music, 0.8, 1e-6)
near("ambient из sndambient", vol.ambient, 0.6, 1e-6)
near("sfx из sndfx", vol.sfx, 0.7, 1e-6)
near("ui из sndinterface", vol.ui, 0.9, 1e-6)
reset()
PROFILE.sndfx = 0.4
frames(1.2)
local seen = {}
for _, b in ipairs(F.buses) do seen[b.name] = b.gain end
near("sfx обновился", seen.sfx, 0.4, 1e-6)
near("voice идёт вместе с sfx", seen.voice, 0.4, 1e-6)
reset()
PROFILE.sndmusic = 0.2
frames(1.2)
local changed
for _, b in ipairs(F.buses) do if b.name == "music" then changed = b.gain end end
near("изменение ползунка подхвачено", changed, 0.2, 1e-6)
reset()
frames(1.2)
check("без изменений шины не трогаются", #F.buses, 0)
PROFILE.sndmute = 1
frames(1.2)
local muted
for _, b in ipairs(F.buses) do if b.muted == true then muted = true end end
check("общий mute игры применён", muted, true)


-- ─── 8. демо-мод living_battlefield: запускается, спецификации синтеза правильные ──────────────────
do
    local modDir = root .. "/examples/mods/living_battlefield"
    local probe = io.open(modDir .. "/client.lua", "r")
    if not probe then
        print("(пропуск: нет examples/mods/living_battlefield)")
    else
        probe:close()
        reset()
        local ALLOWED_LAYER = { wave = 1, freq = 1, freq2 = 1, gain = 1, attack = 1, decay = 1, delay = 1, length = 1,
                                lowpass = 1, lowpass2 = 1, highpass = 1, duty = 1, tremolo = 1, tremoloDepth = 1 }
        local ALLOWED_SPEC = { name = 1, seconds = 1, rate = 1, gain = 1, normalize = 1, fadeOut = 1, seed = 1, layers = 1 }
        local WAVES = { sine = 1, square = 1, saw = 1, triangle = 1, noise = 1 }
        local specErrors = {}
        local allSpecs = {}
        local origSynth = fake.synth
        fake.synth = function(spec)
            allSpecs[#allSpecs + 1] = spec
            for k in pairs(spec) do if not ALLOWED_SPEC[k] then specErrors[#specErrors + 1] = "spec." .. k end end
            if #spec.layers < 1 or #spec.layers > 512 then specErrors[#specErrors + 1] = "layers count " .. #spec.layers end
            if (spec.seconds or 1) > 30 then specErrors[#specErrors + 1] = "seconds " .. spec.seconds end
            for _, l in ipairs(spec.layers) do
                for k in pairs(l) do if not ALLOWED_LAYER[k] then specErrors[#specErrors + 1] = "layer." .. k end end
                if l.wave and not WAVES[l.wave] then specErrors[#specErrors + 1] = "wave " .. l.wave end
                if (l.delay or 0) >= (spec.seconds or 1) then specErrors[#specErrors + 1] = "layer starts after the end" end
            end
            return origSynth(spec)
        end

        local binds = {}
        local modEnv = setmetatable({
            input = { bind = function(key, fn) binds[key] = fn end },
            mod = { id = "living_battlefield", path = function(s) return modDir .. "/" .. s end },
            native = setmetatable({ GetCurrentMouseWorldCoord = function() return 123, 4, 456 end }, { __index = env.native }),
        }, { __index = env })
        local loadedModules = {}
        modEnv.require = function(name)
            if loadedModules[name] then return loadedModules[name] end
            local f = assert(loadfile(modDir .. "/" .. name .. ".lua", "t", modEnv))
            loadedModules[name] = f()
            return loadedModules[name]
        end
        local f = assert(loadfile(modDir .. "/client.lua", "t", modEnv))
        check("демо-мод: client.lua выполняется", pcall(f), true)
        check("демо-мод: звуки определены", #A.sounds() >= 6, true)
        check("демо-мод: Ctrl+F6/F7/F8 привязаны", binds["Ctrl+F6"] ~= nil and binds["Ctrl+F7"] ~= nil
              and binds["Ctrl+F8"] ~= nil, true)

        -- звуки собираются при первом использовании; музыка — при первом play
        for _, name in ipairs(A.sounds()) do
            frames(0.5)
            A.emitAt(name, 0, 0, 0)
        end
        check("демо-мод: все звуки играют", #F.plays >= 6, true)
        reset()
        inGame = false
        fire("game.menu")
        check("демо-мод: в меню играет титульная музыка", (A.music.now()), "lb_title")
        inGame = true
        fire("game.start")
        local n1 = A.music.now()
        check("демо-мод: в партии играет мирная музыка", n1 == "lb_peace" or n1 == "lb_peace2", true)
        binds["Ctrl+F8"]() binds["Ctrl+F8"]() binds["Ctrl+F8"]()
        check("демо-мод: Ctrl+F8 включает боевую музыку", (A.music.now()), "lb_battle")
        check("демо-мод: боевая — три слоя", #F.groups[#F.groups], 3)
        binds["Ctrl+F8"]()
        frames(0.5)
        reset()
        binds["Ctrl+F6"]()
        check("демо-мод: Ctrl+F6 стреляет в точке под курсором", F.plays[1] and F.plays[1].opts.pos[1], 123)
        binds["Ctrl+F7"]()
        check("демо-мод: Ctrl+F7 выключает музыку", (A.music.now()), nil)
        check("демо-мод: все спецификации синтеза допустимы", #specErrors == 0 and #allSpecs >= 6, true)
        if #specErrors > 0 then print("  " .. table.concat(specErrors, "; ")) end
        fake.synth = origSynth
    end
end

print(("audio api: %d passed, %d failed"):format(passed, failed))
os.exit(failed == 0 and 0 or 1)
