-- audio — звук мода: свои файлы и синтез, звуки в мире, события -> звуки, адаптивная музыка.
--
-- Сторона: client (звук у каждого игрока свой, на партию и сеть не влияет). Низкий уровень (load/play/set/
-- bus/duck/listener/synth/...) даёт C++ (core/AudioApi.cpp), здесь — то, что удобно мододелу.
--
-- ─── Звуки по именам ───────────────────────────────────────────────────────────────────────────
--   audio.define("my_mod.shot", {
--       files = { mod.path("audio/shot1.ogg"), mod.path("audio/shot2.ogg") },   -- или file = "..."
--       -- либо без файлов, синтезом:  synth = { seconds = 0.4, layers = { { wave = "noise", decay = 0.1 } } }
--       bus = "sfx", gain = 0.8, pitch = { 0.95, 1.05 },        -- pitch: число или {мин, макс}
--       minDist = 30, maxDist = 400,                            -- затухание в мире (единицы карты)
--       cooldown = 0.05, maxVoices = 6, priority = 40,          -- защита от каши в больших боях
--       echo = { delay = 0.3, count = 2, decay = 0.45 },        -- эхо повторами (работает везде, без EFX)
--   })
--   audio.emit("my_mod.shot")                          -- «в уши» (интерфейс, голос)
--   audio.emitAt("my_mod.shot", x, y, z)               -- в точке мира
--   audio.emitOn("my_mod.engine", handle, { loop = true, follow = true })   -- на объекте, едет с ним
--   audio.stopSound("my_mod.engine", 0.5)              -- остановить все голоса звука (с затуханием)
--
-- ─── События -> звуки ──────────────────────────────────────────────────────────────────────────
--   audio.on("unit.death", { sound = "my_mod.scream", chance = 0.5,
--                            filter = function(handle, base) return base:find("musket") end })
--   audio.on("unit.damage", { sound = function(attacker, target, dmg) return "my_mod.hit" end, at = 2 })
--   -- at: номер аргумента с хендлом объекта (1 по умолчанию, 2 — цель для unit.damage), либо
--   -- pos = function(...) return x, y, z end
--
-- ─── Музыка ────────────────────────────────────────────────────────────────────────────────────
--   audio.music.define("battle", { stems = {                       -- слои играют вместе, как в Wwise/FMOD
--       { file = mod.path("audio/battle_base.ogg") },                           -- основа (from = 0): слышна всегда
--       { file = mod.path("audio/battle_drums.ogg"), from = 0.25, to = 0.55 },  -- включается с накалом боя
--       { file = mod.path("audio/battle_brass.ogg"), from = 0.6,  to = 0.9 } } })
--   audio.music.define("peace", { files = { ".../a.ogg", ".../b.ogg" } })       -- плейлист (по кругу)
--   -- вместо file можно synth = { ... } (описание audio.synth) — музыка прямо из кода, без файлов
--   audio.music.states{ menu = "title", peace = "peace", battle = "battle" }
--   audio.music.auto(true)        -- меню / мир / бой переключаются сами по накалу боя (audio.combat.level())
--   audio.music.play("battle", { fade = 3 }) / audio.music.stop(2) / audio.music.intensity(0.7)
--
-- ─── Прочее ────────────────────────────────────────────────────────────────────────────────────
--   audio.combat.level()          -- накал боя 0..1 (по событиям unit.damage / unit.death)
--   audio.volumes()               -- громкости из настроек игры (ползунки звука) — применяются сами
--   audio.synth{...}              -- клип из описания (C++); audio.status() — состояние движка
--   Вкладка Audio в меню (Insert): микшер, голоса, проверка право/лево.
--
-- Слушатель — по камере игры (C++ ведёт его каждый кадр). Какая сторона «право» — проверяется на слух
-- в вкладке Audio; если зеркально — audio.config{ mirror = true }.

local A = rawget(_ENV, "audio")
if type(A) ~= "table" or A._layered then
    return -- нет аудио (server-окружение) или модуль уже загружен
end
A._layered = true

local floor, min, max, exp, log = math.floor, math.min, math.max, math.exp, math.log
local rnd = math.random

local function clamp(v, lo, hi) if v < lo then return lo elseif v > hi then return hi end return v end
local function smooth(t) t = clamp(t, 0, 1) return t * t * (3 - 2 * t) end

local function report(level, msg)
    local l = rawget(_ENV, "log")
    if type(l) == "table" and type(l[level]) == "function" then pcall(l[level], "audio: " .. msg) end
end

local function number(v, name, default)
    if v == nil then return default end
    local n = tonumber(v)
    if not n or n ~= n or n == math.huge or n == -math.huge then
        error("audio: " .. name .. " must be a number", 3)
    end
    return n
end

-- ═══ время, таймеры, подписки ═══════════════════════════════════════════════════════════════════
local clock = 0            -- секунды реального времени (сумма dt кадров)
local timers = {}          -- { at, fn }
local voices = {}          -- [voice] = { name, born, onEnd, follow = handle }
local counts = {}          -- [name] = сколько голосов звука играет
local frameEmits = 0

local function after(delay, fn) timers[#timers + 1] = { at = clock + delay, fn = fn } end

local function safe(fn, ...)
    local ok, err = pcall(fn, ...)
    if not ok then report("error", tostring(err)) end
    return ok
end

local subs = {}            -- ключ -> id подписки; у каждого потребителя события свой ключ
local function subscribe(key, event, fn)
    if subs[key] then return end
    local ev = rawget(_ENV, "events")
    if type(ev) ~= "table" or type(ev.on) ~= "function" then return end
    subs[key] = ev.on(event, fn)
end

-- ═══ объекты и камера ═══════════════════════════════════════════════════════════════════════════
local function objPos(h)
    local ok, x, y, z = pcall(function()
        local n = native
        return n.GetGameObjectPositionXByHandle(h), n.GetGameObjectPositionYByHandle(h),
               n.GetGameObjectPositionZByHandle(h)
    end)
    if ok and type(x) == "number" and x == x and type(z) == "number" then return x, y or 0, z end
    return nil
end
A.positionOf = objPos

local focus = nil          -- { x, y, z } точка, куда смотрит камера (обновляется ~5 раз/с)
local function readFocus()
    local ok, x, y, z = pcall(function()
        if not game.isInGame() then return nil end
        return camera.target()
    end)
    if ok and type(x) == "number" and x == x then focus = { x = x, y = y or 0, z = z or 0 } else focus = nil end
end

-- ═══ громкости из настроек игры ═════════════════════════════════════════════════════════════════
local profileTimer = 0
local lastVol = {}
local function syncProfile()
    local ok, vols = pcall(function()
        local p = rawget(_ENV, "profile")
        if type(p) ~= "table" then return nil end
        local v = {
            master = tonumber(p.get("sndmaster")), music = tonumber(p.get("sndmusic")),
            ambient = tonumber(p.get("sndambient")), sfx = tonumber(p.get("sndfx")),
            ui = tonumber(p.get("sndinterface")), mute = tonumber(p.get("sndmute")),
        }
        return v
    end)
    if not ok or type(vols) ~= "table" then return end
    for _, bus in ipairs({ "master", "music", "ambient", "sfx", "ui" }) do
        local v = vols[bus]
        if v and lastVol[bus] ~= v then
            lastVol[bus] = v
            A.bus(bus, clamp(v, 0, 1.5))
            if bus == "sfx" then A.bus("voice", clamp(v, 0, 1.5)) end
        end
    end
    local muted = vols.mute and vols.mute == 1
    if lastVol.mute ~= muted then
        lastVol.mute = muted
        A.bus("master", clamp(vols.master or 1, 0, 1.5), muted)
    end
end
function audio.volumes() return lastVol end

-- ═══ звуки по именам ════════════════════════════════════════════════════════════════════════════
local sounds = {}

local function range(v, default)
    if v == nil then return default, default end
    if type(v) == "table" then return number(v[1], "pitch[1]", default), number(v[2] or v[1], "pitch[2]", default) end
    local n = number(v, "pitch", default)
    return n, n
end

function audio.define(name, def)
    if type(name) ~= "string" or name == "" then error("audio.define: name must be a non-empty string", 2) end
    if type(def) ~= "table" then error("audio.define: second argument must be a table", 2) end
    local files = {}
    if type(def.files) == "table" then for _, f in ipairs(def.files) do files[#files + 1] = f end end
    if type(def.file) == "string" then files[#files + 1] = def.file end
    local synths = nil
    if def.synth ~= nil then
        if type(def.synth) ~= "table" then error("audio.define: synth must be a table", 2) end
        synths = def.synth.layers and { def.synth } or def.synth
    end
    if #files == 0 and not synths then
        error("audio.define('" .. name .. "'): need file, files or synth", 2)
    end
    local plo, phi = range(def.pitch, 1)
    local glo, ghi = range(def.gainJitter, 1)
    sounds[name] = {
        name = name, files = files, synths = synths, bus = def.bus or "sfx",
        gain = number(def.gain, "gain", 1), pitchLo = plo, pitchHi = phi, gainLo = glo, gainHi = ghi,
        minDist = def.minDist, maxDist = def.maxDist, rolloff = def.rolloff,
        cooldown = number(def.cooldown, "cooldown", 0), maxVoices = floor(number(def.maxVoices, "maxVoices", 8)),
        priority = floor(number(def.priority, "priority", 50)), loop = def.loop and true or false,
        stream = def.stream and true or false, echo = def.echo, reverb = def.reverb,
        order = def.order or "random", last = -1e9,
    }
    return name
end

-- Клипы загружаются при первом использовании: игра ещё может не создать звук, пока мод читает манифест.
local function resolve(d)
    if d.clips then return d.clips end
    d.clips = {}
    for _, path in ipairs(d.files) do
        local clip, err = A.load(path, { stream = d.stream })
        if clip then d.clips[#d.clips + 1] = clip else report("warn", "'" .. d.name .. "': " .. tostring(err)) end
    end
    if d.synths then
        for _, spec in ipairs(d.synths) do
            local s = {}
            for k, v in pairs(spec) do s[k] = v end
            s.name = s.name or d.name
            local clip, err = A.synth(s)
            if clip then d.clips[#d.clips + 1] = clip else report("warn", "'" .. d.name .. "' synth: " .. tostring(err)) end
        end
    end
    if #d.clips == 0 then report("warn", "'" .. d.name .. "' has no playable clips") end
    return d.clips
end

local function pickClip(d)
    local clips = resolve(d)
    local n = #clips
    if n == 0 then return nil end
    if n == 1 then return clips[1] end
    local i
    if d.order == "cycle" then
        i = ((d.lastIndex or 0) % n) + 1
    else
        i = rnd(n)
        if i == d.lastIndex then i = i % n + 1 end
    end
    d.lastIndex = i
    return clips[i]
end

local function posFromOpts(opts)
    if opts.pos then
        local p = opts.pos
        if p.x then return p.x, p.y or 0, p.z or 0 end
        if #p >= 3 then return p[1], p[2], p[3] end
        if #p == 2 then return p[1], 0, p[2] end
    end
    if opts.x and opts.z then return opts.x, opts.y or 0, opts.z end
    if opts.at then return objPos(opts.at) end
    return nil
end

local function trackEnd(voice, name, opts)
    voices[voice] = { name = name, born = clock, onEnd = opts and opts.onEnd,
                      follow = opts and opts.follow and opts.at or nil }
    counts[name] = (counts[name] or 0) + 1
end

local function play1(d, clip, opts, gainMul, delayIdx)
    local x, y, z = posFromOpts(opts)
    local p = {
        bus = opts.bus or d.bus, gain = d.gain * (opts.gain or 1) * gainMul,
        pitch = (opts.pitch or 1) * (d.pitchLo + (d.pitchHi - d.pitchLo) * rnd()),
        loop = opts.loop == nil and d.loop or opts.loop, priority = opts.priority or d.priority,
        fadeIn = opts.fadeIn, offset = opts.offset, pan = opts.pan, paused = opts.paused,
        reverb = opts.reverb or d.reverb,
    }
    if x then
        p.pos = { x, y, z }
        p.minDist = opts.minDist or d.minDist or 25
        p.maxDist = opts.maxDist or d.maxDist or 300
        p.rolloff = opts.rolloff or d.rolloff or 1
    end
    return A.play(clip, p)
end

-- Сыграть звук. name — имя из audio.define или номер клипа. Возвращает номер голоса или nil.
function audio.emit(name, opts)
    opts = opts or {}
    local d = sounds[name]
    if not d then
        if type(name) == "number" then
            d = { name = "#" .. name, clips = { name }, bus = "sfx", gain = 1, pitchLo = 1, pitchHi = 1, gainLo = 1,
                  gainHi = 1, cooldown = 0, maxVoices = 64, priority = 50, last = -1e9, order = "random", files = {} }
        else
            error("audio.emit: unknown sound '" .. tostring(name) .. "' (audio.define it first)", 2)
        end
    end
    if frameEmits >= 24 then return nil end                      -- защита от лавины событий в один кадр
    if opts.delay and opts.delay > 0 then
        local o2 = {}
        for k, v in pairs(opts) do o2[k] = v end
        o2.delay = nil
        after(opts.delay, function() safe(A.emit, name, o2) end)
        return nil
    end
    if d.cooldown > 0 and clock - d.last < d.cooldown then return nil end
    if (counts[d.name] or 0) >= d.maxVoices then return nil end
    local clip = pickClip(d)
    if not clip then return nil end
    local gainMul = d.gainLo + (d.gainHi - d.gainLo) * rnd()
    local v = play1(d, clip, opts, gainMul)
    if not v then return nil end
    d.last = clock
    frameEmits = frameEmits + 1
    trackEnd(v, d.name, opts)
    -- эхо повторами: каждое тише и чуть ниже по тону (EFX-реверберации у игры может не быть)
    local echo = opts.echo
    if echo == nil then echo = d.echo end
    if type(echo) == "table" then
        local delay, count, decay = number(echo.delay, "echo.delay", 0.3), floor(number(echo.count, "echo.count", 2)),
                                    number(echo.decay, "echo.decay", 0.45)
        local o2 = {}
        for k, val in pairs(opts) do o2[k] = val end
        o2.follow, o2.onEnd, o2.loop = nil, nil, false
        for i = 1, count do
            local g = decay ^ i
            after(delay * i, function()
                local ep = {}
                for k, val in pairs(o2) do ep[k] = val end
                ep.gain = (opts.gain or 1) * g
                ep.pitch = (opts.pitch or 1) * (1 - 0.02 * i)
                safe(function()
                    local ev = play1(d, clip, ep, gainMul)
                    if ev then trackEnd(ev, d.name .. ".echo", nil) end
                end)
            end)
        end
    end
    return v
end

function audio.emitAt(name, x, y, z, opts)
    local o = {}
    if opts then for k, v in pairs(opts) do o[k] = v end end
    o.pos = { x, y or 0, z }
    return A.emit(name, o)
end

function audio.emitOn(name, handle, opts)
    local o = {}
    if opts then for k, v in pairs(opts) do o[k] = v end end
    o.at = handle
    return A.emit(name, o)
end

function audio.stopSound(name, fade)
    for v, info in pairs(voices) do
        if info.name == name then A.stop(v, fade or 0) end
    end
end

function audio.sounds()
    local list = {}
    for name in pairs(sounds) do list[#list + 1] = name end
    table.sort(list)
    return list
end

-- ═══ события -> звуки ═══════════════════════════════════════════════════════════════════════════
local rules = {}   -- event -> { rule, ... }
local ruleId = 0

local function dispatch(event, ...)
    local list = rules[event]
    if not list then return end
    local args = table.pack(...)
    for _, rule in ipairs(list) do
        if not rule.chance or rnd() <= rule.chance then
            safe(function()
                if rule.filter and not rule.filter(table.unpack(args, 1, args.n)) then return end
                if rule.run then return rule.run(table.unpack(args, 1, args.n)) end
                local name = rule.sound
                if type(name) == "function" then name = name(table.unpack(args, 1, args.n)) end
                if not name then return end
                local opts = { gain = rule.gain, echo = rule.echo }
                if rule.pos then
                    local x, y, z = rule.pos(table.unpack(args, 1, args.n))
                    if not x then return end
                    opts.pos = { x, y or 0, z }
                else
                    local idx = rule.at or ((event == "unit.damage") and 2 or 1)
                    if idx then
                        local h = args[idx]
                        if type(h) == "number" then
                            local x, y, z = objPos(h)
                            if not x then return end
                            opts.pos = { x, y, z }
                        end
                    end
                end
                A.emit(name, opts)
            end)
        end
    end
end

function audio.on(event, rule)
    if type(event) ~= "string" then error("audio.on: event must be a string", 2) end
    if type(rule) == "function" then rule = { run = rule } end
    if type(rule) ~= "table" or not (rule.sound or rule.run) then
        error("audio.on: rule needs sound = name|function or run = function", 2)
    end
    ruleId = ruleId + 1
    rule.id = ruleId
    rules[event] = rules[event] or {}
    table.insert(rules[event], rule)
    subscribe("rules:" .. event, event, function(ev, ...) dispatch(event, ...) end)
    return ruleId
end

function audio.off(id)
    for _, list in pairs(rules) do
        for i = #list, 1, -1 do if list[i].id == id then table.remove(list, i) end end
    end
end

-- ═══ накал боя ══════════════════════════════════════════════════════════════════════════════════
local CMB = { score = 0, halfLife = 6, fullRate = 25, hitWeight = 1, deathWeight = 5, farWeight = 0.25,
                 viewRadius = 90, viewRatio = 1, budget = 30, enabled = false, lastLevel = 0 }
audio.combat = {}

local function combatScale() return CMB.fullRate * CMB.halfLife / log(2) end

local function addCombat(weight, h)
    local ratio = CMB.viewRatio
    if CMB.budget >= 1 and focus and h then
        local x, _, z = objPos(h)
        if x then
            CMB.budget = CMB.budget - 1
            local dx, dz = x - focus.x, z - focus.z
            local inView = (dx * dx + dz * dz) <= CMB.viewRadius * CMB.viewRadius
            CMB.viewRatio = CMB.viewRatio * 0.9 + (inView and 0.1 or 0)
            ratio = inView and 1 or 0
        end
    end
    CMB.score = CMB.score + weight * (CMB.farWeight + (1 - CMB.farWeight) * ratio)
end

function audio.combat.enable(on)
    if on == false then CMB.enabled = false return end
    if CMB.enabled then return end
    CMB.enabled = true
    subscribe("CMB:damage", "unit.damage", function(_, attacker, target)
        if CMB.enabled then addCombat(CMB.hitWeight, target) end
    end)
    subscribe("CMB:death", "unit.death", function(_, h) if CMB.enabled then addCombat(CMB.deathWeight, h) end end)
end

function audio.combat.config(t)
    for _, k in ipairs({ "halfLife", "fullRate", "hitWeight", "deathWeight", "farWeight", "viewRadius" }) do
        if t[k] ~= nil then CMB[k] = number(t[k], k) end
    end
    return CMB
end

function audio.combat.level() return clamp(CMB.score / combatScale(), 0, 1) end
function audio.combat.add(weight) CMB.score = CMB.score + number(weight, "weight") end
function audio.combat.reset() CMB.score = 0 CMB.viewRatio = 1 end

-- ═══ музыка ═════════════════════════════════════════════════════════════════════════════════════
local MU = {
    defs = {}, states = {}, cur = nil, state = nil, vanilla = "mute", volume = 1, auto = false,
    intensityManual = nil, smoothI = 0, layerTimer = 0, vanillaMuted = false, vanillaTimer = 0,
    hold = { battle = 0, peace = 0 }, enter = 0.35, leave = 0.12, holdIn = 2, holdOut = 10,
    fade = 3, history = {},
}
audio.music = {}
local clips = {}   -- путь или таблица synth -> клип

-- Источник музыки — путь к файлу (потоковый) или описание audio.synth (процедурная музыка).
local function musicClip(src)
    if clips[src] then return clips[src] end
    local clip, err
    if type(src) == "table" then
        clip, err = A.synth(src)
    else
        clip, err = A.load(src, { stream = true })
    end
    if not clip then report("warn", "music '" .. tostring(type(src) == "table" and src.name or src) .. "': " .. tostring(err)) return nil end
    clips[src] = clip
    return clip
end

function audio.music.define(name, def)
    if type(name) ~= "string" or type(def) ~= "table" then error("audio.music.define(name, {...})", 2) end
    local d = { name = name, gain = number(def.gain, "gain", 1), loop = def.loop, shuffle = def.shuffle ~= false,
                bus = def.bus or "music", tracks = {}, stems = nil }
    if def.stems then
        d.stems = {}
        for i, s in ipairs(def.stems) do
            if type(s) ~= "table" or not (type(s.file) == "string" or type(s.synth) == "table") then
                error("audio.music.define: stems[" .. i .. "] needs file or synth", 2)
            end
            d.stems[#d.stems + 1] = { file = s.file or s.synth, from = number(s.from, "from", 0),
                                      to = number(s.to, "to", 1), gain = number(s.gain, "gain", 1) }
        end
        if #d.stems == 0 then error("audio.music.define: stems is empty", 2) end
    else
        if type(def.files) == "table" then for _, f in ipairs(def.files) do d.tracks[#d.tracks + 1] = f end end
        if type(def.file) == "string" then d.tracks[#d.tracks + 1] = def.file end
        if type(def.synth) == "table" then d.tracks[#d.tracks + 1] = def.synth end
        if #d.tracks == 0 then error("audio.music.define('" .. name .. "'): need file, files, synth or stems", 2) end
    end
    MU.defs[name] = d
    return name
end

-- Штатная музыка игры: глушим, пока играет наша; возвращаем так, как велит профиль (общий mute звука).
local function applyVanilla(mute)
    return pcall(function()
        if mute then
            A.vanilla.mute("svgMusic", true)
        else
            local muted = false
            local p = rawget(_ENV, "profile")
            if type(p) == "table" then muted = tonumber(p.get("sndmute")) == 1 end
            A.vanilla.mute("svgMusic", muted)
        end
    end)
end

local function setVanilla(mute)
    if MU.vanilla ~= "mute" and mute then return end
    if mute == MU.vanillaMuted then return end
    MU.vanillaMuted = mute
    if not applyVanilla(mute) then MU.vanillaMuted = not mute end
end

-- Громкость слоя при накале боя: from <= 0 — слой звучит всегда; иначе нарастает от from до to.
local function stemTarget(stem, intensity)
    if stem.from <= 0 then return stem.gain end
    return stem.gain * smooth((intensity - stem.from) / max(stem.to - stem.from, 0.01))
end

local function currentIntensity()
    return MU.intensityManual or MU.smoothI
end

local function startInstance(d, fade, trackIndex)
    local inst = { def = d, name = d.name, voices = {}, started = clock, fade = fade }
    if d.stems then
        local items = {}
        local I = currentIntensity()
        for i, stem in ipairs(d.stems) do
            local clip = musicClip(stem.file)
            if not clip then return nil end
            items[i] = { clip, { bus = d.bus, gain = stemTarget(stem, I) * d.gain * MU.volume, loop = d.loop ~= false,
                                 fadeIn = fade, priority = 95 } }
        end
        local ids = A.playGroup(items)
        for i, v in ipairs(ids) do
            if v then inst.voices[#inst.voices + 1] = { voice = v, stem = d.stems[i], gain = -1 } voices[v] = { name = "music:" .. d.name, born = clock } end
        end
        if #inst.voices == 0 then return nil end
    else
        local path = d.tracks[trackIndex]
        local clip = musicClip(path)
        if not clip then return nil end
        local v = A.play(clip, { bus = d.bus, gain = d.gain * MU.volume, loop = #d.tracks == 1 and d.loop ~= false,
                                 fadeIn = fade, priority = 95 })
        if not v then return nil end
        voices[v] = { name = "music:" .. d.name, born = clock }
        local info = A.clip(clip)
        inst.voices[1] = { voice = v, clip = clip, seconds = info and info.seconds or 0 }
        inst.trackIndex = trackIndex
    end
    return inst
end

local function stopInstance(inst, fade)
    if not inst then return end
    for _, vv in ipairs(inst.voices) do A.stop(vv.voice, fade) end
    inst.ending = true
end

local function nextTrack(d, lastIndex)
    local n = #d.tracks
    if n == 1 then return 1 end
    if not d.shuffle then return (lastIndex or 0) % n + 1 end
    local i = rnd(n)
    if i == lastIndex then i = i % n + 1 end
    return i
end

-- Запустить музыку по имени. opts.fade — секунды перекрёстного перехода; opts.restart — перезапуск того же.
function audio.music.play(name, opts)
    opts = opts or {}
    local d = MU.defs[name]
    if not d then error("audio.music.play: unknown music '" .. tostring(name) .. "' (audio.music.define it first)", 2) end
    if MU.cur and MU.cur.name == name and not MU.cur.ending and not opts.restart then return true end
    local fade = number(opts.fade, "fade", MU.fade)
    local inst = startInstance(d, fade, d.stems and nil or nextTrack(d, nil))
    if not inst then return false end
    local old = MU.cur
    MU.cur = inst
    if old then stopInstance(old, fade) end
    setVanilla(true)
    return true
end

function audio.music.stop(fade)
    fade = number(fade, "fade", MU.fade)
    if MU.cur then stopInstance(MU.cur, fade) MU.cur = nil end
    MU.state = nil
    if fade <= 0.01 then setVanilla(false) else after(fade + 0.2, function() if not MU.cur then setVanilla(false) end end) end
end

function audio.music.volume(v)
    if v ~= nil then
        MU.volume = clamp(number(v, "volume"), 0, 2)
        if MU.cur then
            for _, vv in ipairs(MU.cur.voices) do
                if not vv.stem then A.set(vv.voice, { gain = MU.cur.def.gain * MU.volume, gainTime = 0.3 }) end
            end
            MU.layerTimer = 0 -- стемы пересчитаются на ближайшем шаге
        end
    end
    return MU.volume
end

function audio.music.vanilla(mode)
    if mode ~= nil then
        if mode ~= "mute" and mode ~= "keep" then error("audio.music.vanilla: 'mute' or 'keep'", 2) end
        MU.vanilla = mode
        if mode == "keep" then setVanilla(false) elseif MU.cur then setVanilla(true) end
    end
    return MU.vanilla
end

-- Накал для слоёв: число 0..1 вручную (nil — вернуться к боевому счётчику).
function audio.music.intensity(v)
    if v == nil then return currentIntensity() end
    if v == false then MU.intensityManual = nil return currentIntensity() end
    MU.intensityManual = clamp(number(v, "intensity"), 0, 1)
    return MU.intensityManual
end

function audio.music.now()
    return MU.cur and MU.cur.name or nil, MU.state, currentIntensity()
end

function audio.music.states(map)
    if type(map) ~= "table" then error("audio.music.states{ menu=, peace=, battle=, victory=, defeat= }", 2) end
    for state, v in pairs(map) do
        local list = type(v) == "table" and v or { v }
        for _, n in ipairs(list) do
            if not MU.defs[n] then error("audio.music.states: '" .. tostring(n) .. "' is not defined (state " .. state .. ")", 2) end
        end
        MU.states[state] = list
    end
end

function audio.music.state(state, opts)
    local list = MU.states[state]
    MU.state = state
    if not list then return false end
    local pick = list[1]
    if #list > 1 then
        pick = list[rnd(#list)]
        if pick == (MU.cur and MU.cur.name) then pick = list[rnd(#list)] end
    end
    return A.music.play(pick, opts)
end

-- Автоматика: меню -> мир -> бой по накалу (audio.combat). Названия состояний — audio.music.states.
function audio.music.auto(on)
    if on == false then MU.auto = false return end
    MU.auto = true
    audio.combat.enable(true)
    -- мод мог загрузиться уже внутри меню или партии — стартуем с подходящего состояния
    local ok, inGame = pcall(function() return game.isInGame() end)
    if MU.states[inGame and "peace" or "menu"] and not MU.cur then
        A.music.state(ok and inGame and "peace" or "menu")
    end
    subscribe("music:menu", "game.menu", function() if MU.auto then A.music.state("menu") end end)
    subscribe("music:start", "game.start", function()
        if MU.auto then audio.combat.reset() MU.smoothI = 0 A.music.state("peace") end
    end)
    subscribe("music:end", "game.end", function() if MU.auto then A.music.state("menu") end end)
end

function audio.music.config(t)
    for _, k in ipairs({ "enter", "leave", "holdIn", "holdOut", "fade" }) do
        if t[k] ~= nil then MU[k] = number(t[k], k) end
    end
end

-- Слои: громкость каждого стема следит за накалом (4 раза в секунду, движок сам сглаживает).
local function updateLayers()
    local inst = MU.cur
    if not inst or not inst.def.stems then return end
    local I = currentIntensity()
    for _, vv in ipairs(inst.voices) do
        local g = stemTarget(vv.stem, I) * inst.def.gain * MU.volume
        if math.abs(g - vv.gain) > 0.01 then
            vv.gain = g
            A.set(vv.voice, { gain = g, gainTime = 0.5 })
        end
    end
end

local function updateAutoState(dt)
    if not MU.auto or (MU.state ~= "peace" and MU.state ~= "battle") then return end
    local level = audio.combat.level()
    if MU.state == "peace" then
        MU.hold.battle = level >= MU.enter and (MU.hold.battle + dt) or 0
        if MU.hold.battle >= MU.holdIn and MU.states.battle then MU.hold.battle = 0 A.music.state("battle") end
    else
        MU.hold.peace = level <= MU.leave and (MU.hold.peace + dt) or 0
        if MU.hold.peace >= MU.holdOut and MU.states.peace then MU.hold.peace = 0 A.music.state("peace") end
    end
end

-- Плейлист: перед концом трека (или когда он закончился) — следующий с перекрытием.
local function updatePlaylist()
    local inst = MU.cur
    if not inst or inst.ending or inst.def.stems then return end
    local d = inst.def
    if #d.tracks == 1 and d.loop ~= false then
        local only = inst.voices[1]
        if only and A.voice(only.voice) then return end -- зациклен самим движком; пропал — ниже перезапустим
    end
    local vv = inst.voices[1]
    local info = vv and A.voice(vv.voice)
    local remaining = info and (vv.seconds - info.time) or 0
    local single = #d.tracks == 1
    if not info then
        -- трек закончился (или его выбили): играем следующий, либо тот же по кругу, либо замолкаем
        if single and d.loop == false then
            MU.cur = nil
            setVanilla(false)
            return
        end
        inst.queued = true
        local nxt = startInstance(d, 0.5, nextTrack(d, inst.trackIndex))
        if nxt then MU.cur = nxt else MU.cur = nil setVanilla(false) end
    elseif not single and vv.seconds > 0 and remaining <= MU.fade and not inst.queued then
        inst.queued = true -- перекрёстный переход до конца трека
        local nxt = startInstance(d, MU.fade, nextTrack(d, inst.trackIndex))
        if nxt then
            MU.cur = nxt
            stopInstance(inst, MU.fade)
        end
    end
end

-- ═══ покадровая работа (зовёт C++ каждый кадр, в том числе в меню) ═══════════════════════════════
local followTimer, focusTimer = 0, 0

function audio._frame(dt)
    dt = clamp(dt or 0, 0, 0.25)
    clock = clock + dt
    frameEmits = 0

    -- голоса, закончившиеся в потоке аудио
    for _, id in ipairs(A.poll()) do
        local info = voices[id]
        if info then
            voices[id] = nil
            counts[info.name] = max(0, (counts[info.name] or 1) - 1)
            if info.onEnd then safe(info.onEnd, id) end
        end
    end

    -- таймеры (эхо, отложенные звуки)
    if #timers > 0 then
        local due = {}
        for i = #timers, 1, -1 do
            if timers[i].at <= clock then due[#due + 1] = table.remove(timers, i) end
        end
        table.sort(due, function(a, b) return a.at < b.at end)
        for _, t in ipairs(due) do safe(t.fn) end
    end

    profileTimer = profileTimer - dt
    if profileTimer <= 0 then profileTimer = 1.0 syncProfile() end

    focusTimer = focusTimer - dt
    if focusTimer <= 0 then focusTimer = 0.2 readFocus() end

    -- звуки на объектах: едут за ними; пропавший объект — звук гаснет
    followTimer = followTimer - dt
    if followTimer <= 0 then
        followTimer = 0.1
        for v, info in pairs(voices) do
            if info.follow then
                local x, y, z = objPos(info.follow)
                if x then A.set(v, { pos = { x, y, z } }) else A.stop(v, 0.2) info.follow = nil end
            end
        end
    end

    -- накал боя и музыка
    if CMB.enabled then
        CMB.score = CMB.score * 0.5 ^ (dt / CMB.halfLife)
        CMB.budget = min(30, CMB.budget + dt * 30)
        local target = audio.combat.level()
        local tau = target > MU.smoothI and 1.5 or 6
        MU.smoothI = MU.smoothI + (target - MU.smoothI) * (1 - exp(-dt / tau))
    end
    MU.layerTimer = MU.layerTimer - dt
    if MU.layerTimer <= 0 then
        MU.layerTimer = 0.25
        updateLayers()
        updatePlaylist()
        updateAutoState(0.25)
    end
    -- игра могла вернуть свою музыку (смена настроек): подтверждаем раз в 5 секунд, пока играем свою
    MU.vanillaTimer = MU.vanillaTimer - dt
    if MU.vanillaTimer <= 0 then
        MU.vanillaTimer = 5
        if MU.cur and MU.vanilla == "mute" then MU.vanillaMuted = false setVanilla(true) end
    end
end

-- Примитивы C++ (core/AudioApi.cpp) названы здесь явно, чтобы их знала проверка модов (tools/modcheck.py):
-- она берёт список функций из api/*.lua. Присваивание самому себе ничего не меняет.
audio.available = audio.available
audio.status = audio.status
audio.load = audio.load
audio.synth = audio.synth
audio.config = audio.config
audio.unload = audio.unload
audio.clip = audio.clip
audio.play = audio.play
audio.playGroup = audio.playGroup
audio.stop = audio.stop
audio.stopAll = audio.stopAll
audio.pause = audio.pause
audio.alive = audio.alive
audio.set = audio.set
audio.seek = audio.seek
audio.voice = audio.voice
audio.voices = audio.voices
audio.poll = audio.poll
audio.bus = audio.bus
audio.master = audio.master
audio.duck = audio.duck
audio.unduck = audio.unduck
audio.listener = audio.listener
audio.reverb = audio.reverb
audio.reverbAvailable = audio.reverbAvailable
audio.reverbPresets = audio.reverbPresets

-- Этот файл перезагружают вместе со всеми модами: возвращаем штатную музыку и ставим ducking по умолчанию.
applyVanilla(false)
pcall(function()
    A.duck("music", "voice", 0.45, 0.15, 0.8)
    A.duck("ambient", "voice", 0.6, 0.15, 0.8)
end)
