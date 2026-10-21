-- Cine Studio — клиентская половина окна управления кинематографом (cine, api/77_cine.lua).
--
-- Страница web/studio.html работает в окружении консоли (server) и таблицы cine не видит, поэтому общаются через
-- почтовый ящик bridge: страница кладёт команды (JSON) в канал "cinestudio", здесь их разбирают каждый кадр
-- (cine.onFrame — идёт и на паузе, и в меню), а состояние уходит обратно на страницу через web.eval.
--
--   Ctrl+Shift+C   открыть/закрыть окно (в фоторежиме — выйти из него)
--   Ctrl+Shift+K   добавить ключ пути из текущего вида камеры (окно открыто)
--   Ctrl+Shift+P   фоторежим: первый раз — войти, дальше — снимок экрана
--
-- Полосы, затемнение и титры рисует эта же страница. Если их включил чужой мод (cine.letterbox, cine.title ...), а
-- никакой страницы на экране нет, окно открывается само в режиме «только оверлей» и закрывается, когда оверлей погас.
-- Из консоли без страницы всё то же доступно напрямую: .lua cine.play("fly")

local CH = "cinestudio"
local PAGE = "studio"
local PUSH_EVERY = 0.2   -- состояние на страницу: 5 раз в секунду, чаще человеку не нужно
local MAX_PER_FRAME = 16 -- команд за кадр
local OVERLAY_GRACE = 1.0 -- сколько оверлей должен пробыть пустым, чтобы авто-окно закрылось

local S = { path = nil, killcam = false, shotN = 0, lastShot = nil, saved = nil, auto = false, emptyFor = 0, acc = 0,
            error = nil, errorAt = 0 }

local function pageOpen()
    if not web.isOpen() then return false end
    local ok, url = pcall(web.url)
    return ok and type(url) == "string" and url:find("/cinestudio/web/", 1, true) ~= nil
end

local function push(fn, value)
    if not pageOpen() then return end
    web.eval("window.cineStudio&&cineStudio." .. fn .. "(" .. json.encode(value) .. ")")
end

-- Фоторежим: только поля, которые есть в окне, и в разумных пределах.
local LOOK = { saturation = { 0, 2 }, contrast = { 0, 2 }, brightness = { 0, 2 }, bloom = { 0, 1 },
               vignetteInner = { 0, 2 }, vignetteOuter = { 0, 3 } }

local function refreshSaved() S.saved = cine.list() end

local function keysOf(p)
    local out = {}
    for i, k in ipairs(p.keys) do
        out[i] = { t = k.t, x = k.x, z = k.z, yaw = k.yaw, pitch = k.pitch, dist = k.dist }
    end
    return out
end

local function snapshot()
    local on, style = cine.director.active()
    local p = S.path
    local look -- текущие значения полей фоторежима: чтобы ползунки начинались с настоящих значений
    if cine.photo.active() then
        look = {}
        for key in pairs(LOOK) do
            local ok, v = pcall(cine.driver.fxRead, key)
            if ok and type(v) == "number" then look[key] = v end
        end
    end
    return {
        mode = S.auto and "overlay" or "panel",
        inGame = game.isInGame() and true or false,
        net = game.mode(),
        canSlowmo = game.mode() == "offline",
        play = cine.state(),
        path = p and { name = p.name, duration = p:duration(), keys = keysOf(p) } or nil,
        saved = S.saved or {},
        director = { on = on and true or false, style = style },
        killcam = S.killcam,
        photo = cine.photo.active() and true or false,
        slowmo = cine.slowmoActive() and true or false,
        lastShot = S.lastShot,
        error = S.error,
        look = look,
    }
end

local function pushState() push("onState", snapshot()) end

local function openPage()
    bridge.clear(CH) -- сообщения прошлого сеанса окна не нужны
    web.open(PAGE)
    web.passthrough(true) -- прозрачное пропускает мышь в игру
end

-- ─── команды страницы ───────────────────────────────────────────────────────────────────────────
local function needPath()
    if not S.path then S.path = cine.getPath("path1") or cine.path("path1") end
    return S.path
end

local function num(v, default, lo, hi)
    local n = tonumber(v)
    if not n or n ~= n or n == math.huge or n == -math.huge then return default end
    if lo and n < lo then n = lo end
    if hi and n > hi then n = hi end
    return n
end

local function keyAt(m)
    local p = needPath()
    local i = math.tointeger(tonumber(m.i))
    local k = i and p.keys[i]
    if not k then error("no such key") end
    return p, i, k
end

local function stopPlayback()
    if cine.playing() then cine.stop(true) end
end

local CMD = {}

function CMD.hello()
    refreshSaved()
    pushState()
    push("onOverlay", cine.overlayState())
end

function CMD.newPath(m) S.path = cine.path(tostring(m.name or "")) end

function CMD.selectPath(m)
    local p = cine.getPath(tostring(m.name))
    if not p then
        local loaded, why = cine.load(tostring(m.name))
        if not loaded then error(why or "no such path") end
        p = loaded
    end
    S.path = p
end

function CMD.loadPath(m)
    local p, why = cine.load(tostring(m.name))
    if not p then error(why or "cannot load") end
    S.path = p
end

function CMD.savePath()
    cine.save(needPath())
    refreshSaved()
end

function CMD.deletePath(m)
    cine.delete(tostring(m.name))
    refreshSaved()
end

function CMD.addKey(m)
    stopPlayback()
    needPath():addCurrent(num(m.dt, 3, 0.1, 600))
end

function CMD.delKey(m)
    local p, i = keyAt(m)
    p:remove(i)
end

function CMD.goKey(m)
    local p, _, k = keyAt(m)
    stopPlayback()
    cine.preview(p, k.t)
end

-- Заменить вид ключа текущей камерой (время остаётся).
function CMD.updateKey(m)
    local p, i, k = keyAt(m)
    local view = cine.driver.read()
    if not view then error("cannot read the camera") end
    view.y = nil
    p:insert(k.t, view)
end

function CMD.setKeyTime(m)
    local p, i, k = keyAt(m)
    local t = num(m.t, k.t, 0, 3600)
    local copy = { x = k.x, z = k.z, y = k.y, yaw = k.yaw, pitch = k.pitch, dist = k.dist, ease = k.ease, fx = k.fx }
    p:remove(i)
    p:insert(t, copy)
end

function CMD.play(m)
    cine.play(needPath(), { speed = num(m.speed, 1, 0.05, 8), loop = m.loop and true or false,
                            letterbox = m.letterbox and true or false,
                            fadeIn = m.fade and 0.8 or nil, fadeOut = m.fade and 0.8 or nil })
end

-- Показать вид пути в момент t (ползунок окна, когда путь не играет).
function CMD.previewAt(m)
    stopPlayback()
    cine.preview(needPath(), num(m.t, 0, 0, 3600))
end

function CMD.pause(m) cine.pause(m.on ~= false) end
function CMD.stop() cine.stop() end
function CMD.seek(m) cine.seek(num(m.t, 0, 0, 3600)) end
function CMD.speed(m) cine.speed(num(m.v, 1, 0.05, 8)) end

function CMD.director(m)
    local style = m.style
    local opts = { style = style }
    if style == "orbit" then
        local v = cine.driver.read()
        if not v then error("cannot read the camera") end
        opts.x, opts.z, opts.dist, opts.pitch = v.x, v.z, v.dist, v.pitch
    end
    cine.director.start(opts)
end

function CMD.directorStop() cine.director.stop() end

function CMD.killcam(m)
    S.killcam = m.on and true or false
    if S.killcam then
        cine.killcam({ seconds = num(m.seconds, 3.5, 1, 20), slowmo = m.slowmo and 0.35 or nil })
    else
        cine.killcam(false)
    end
end

function CMD.slowmo(m)
    local ok, why = cine.slowmo(num(m.factor, 0.3, 0.05, 1), num(m.seconds, 2, 0.2, 30))
    if not ok then error(why) end
end

function CMD.letterbox(m) cine.letterbox(m.on and true or false) end

function CMD.fade(m)
    local to = m.to == "clear" and "clear" or (m.to == "white" and "white" or "black")
    cine.fade(to, num(m.seconds, 1, 0.05, 30))
end

function CMD.title(m)
    local text = tostring(m.text or ""):sub(1, 120)
    local sub = m.sub and tostring(m.sub):sub(1, 160) or nil
    if sub == "" then sub = nil end
    cine.title(text, sub, num(m.seconds, 4, 0.5, 30))
end

function CMD.photoEnter(m) cine.photo.enter({ pause = m.pause ~= false, hideUi = m.hideUi ~= false }) end
function CMD.photoExit() cine.photo.exit() end

function CMD.photoLook(m)
    local values = {}
    for key, range in pairs(LOOK) do
        local v = tonumber(m[key])
        if v and v == v then values[key] = num(v, range[1], range[1], range[2]) end
    end
    if next(values) then cine.photo.look(values) end
end

function CMD.photoShot(m)
    local name = tostring(m.name or "")
    if not name:match("^[%w_%-]+$") then
        S.shotN = S.shotN + 1
        name = ("shot_%03d"):format(S.shotN)
    end
    S.lastShot = cine.photo.shot(name)
end

local function cleanError(err)
    return (tostring(err):gsub("^[^\n]-:%d+: ", ""))
end

local function handle(text)
    local m = json.decode(text)
    if type(m) ~= "table" or type(m.cmd) ~= "string" then return end
    local fn = CMD[m.cmd]
    if not fn then
        S.error, S.errorAt = "unknown command: " .. m.cmd:sub(1, 40), os.clock()
        pushState()
        return
    end
    local ok, err = pcall(fn, m)
    if ok then
        S.error = nil
    else
        S.error, S.errorAt = cleanError(err), os.clock()
        log.warn("[cinestudio] " .. m.cmd .. ": " .. S.error)
    end
    pushState()
end

-- ─── ввод и кадр ────────────────────────────────────────────────────────────────────────────────
local function overlayEmpty(st)
    return st.bars < 0.0005 and st.fade < 0.0005 and st.title == nil
end

cine.onFrame(function(dt)
    for _ = 1, MAX_PER_FRAME do
        local text = bridge.poll(CH)
        if not text then break end
        handle(text)
    end
    if not pageOpen() then
        S.auto = false
        return
    end
    S.acc = S.acc + dt
    if S.acc >= PUSH_EVERY then
        S.acc = 0
        pushState()
    end
    -- окно, открытое самим оверлеем, закрывается, когда оверлей погас
    if S.auto then
        if overlayEmpty(cine.overlayState()) then
            S.emptyFor = S.emptyFor + dt
            if S.emptyFor >= OVERLAY_GRACE then
                S.auto = false
                web.close()
            end
        else
            S.emptyFor = 0
        end
    end
end)

cine.on("overlay", function(_, st)
    if pageOpen() then
        push("onOverlay", st)
    elseif not overlayEmpty(st) and not web.isOpen() then
        -- кто-то включил полосы/титры, а рисовать некому: открываем страницу «только оверлей»
        S.auto, S.emptyFor = true, 0
        openPage()
    end
end)

input.bind("Ctrl+Shift+C", function()
    if cine.photo.active() then
        cine.photo.exit()
        pushState()
    elseif pageOpen() and S.auto then
        S.auto = false -- оверлей уже на экране: превращаем его в обычное окно
        pushState()
    elseif pageOpen() then
        web.close()
    else
        S.auto = false
        openPage()
    end
end)

input.bind("Ctrl+Shift+K", function()
    if not pageOpen() or not game.isInGame() then return end
    local ok, err = pcall(function()
        stopPlayback()
        needPath():addCurrent(3)
    end)
    S.error = ok and nil or cleanError(err)
    pushState()
end)

input.bind("Ctrl+Shift+P", function()
    if not game.isInGame() then return end
    local ok, err = pcall(function()
        if not cine.photo.active() then
            cine.photo.enter({})
        else
            CMD.photoShot({})
        end
    end)
    if not ok then log.warn("[cinestudio] photo: " .. cleanError(err)) end
    pushState()
end)

log.info("[cinestudio] готов: Ctrl+Shift+C (окно), Ctrl+Shift+K (ключ), Ctrl+Shift+P (фото)")
