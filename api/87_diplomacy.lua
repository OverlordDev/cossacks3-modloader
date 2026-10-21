-- diplomacy — отношения сторон: союз / нейтралитет / война / перемирие, события, защита приказов и урона.
--
--   diplomacy.set(0, 1, "ally")                  -- симметрично: 0->1 и 1->0 (опция asymmetric = true — только 0->1)
--   diplomacy.set(0, { 1, 2 }, "war")            -- сразу несколько сторон
--   diplomacy.get(0, 1)                          --> "ally" | "neutral" | "war" | "truce" | "self"
--   diplomacy.canAttack(0, 1)                    --> false при союзе, перемирии и для самого себя
--   diplomacy.truce(0, 1, { duration = 300, shareVision = true, showAsAlly = true, cancelQueuedAttacks = true,
--                           after = "war" })     -- after: во что перейти по окончании (по умолчанию — как было)
--   diplomacy.endTruce(0, 1)
--   diplomacy.shareVision(0, 1, true)            -- флаг «общий туман» (само раскрытие тумана — движок, см. отчёт)
--   diplomacy.shareControl(0, 1, true)           -- флаг «общий контроль»
--   diplomacy.onChange(function(ev) end)         -- ev = { a, b, old, new, reason, seq, tick, duration }
--
-- ОТ КОМАНДЫ ИГРОКА ДИПЛОМАТИЯ ОТДЕЛЕНА: team в gMap.players не трогаем (пересадка ломает победу, статистику и
-- распределение игроков). Без явных правил отношение берётся из team: одна команда — союз, разные — война.
--
-- ЗАЩИТА ставится в двух местах (нельзя полагаться на блокировку клика):
--   1. при создании приказа — событие unit.order (приказ ЛЮБОМУ юниту: игрок, ИИ, сеть, скрипт) и player.order
--      с целью атаки; в обоих случаях обработчик возвращает true и приказ отменяется;
--   2. перед применением урона — diplomacy.checkDamage(attacker, target). diplomacy.guard{ damage = "block" } отменяет
--      удар в начале _misc_DoDamage (событие unit.damage.guard, до unit.damage; в игре не проверено). Запасной путь
--      без патча: diplomacy.guard{ damage = "refund" } возвращает отнятые hp (убийственный удар вернуть нельзя).
--
-- MULTIPLAYER. Менять отношения можно только в server/shared (game.exec); читать — везде. Состояние живёт в Lua каждой
-- машины, поэтому менять его нужно ОДИНАКОВО у всех — в shared-коде на game.tick/net.sync, а не по клику одного игрока.
-- Каждая команда: { kind, seq, tick, source, a, targets, relation, duration, ... }. seq растёт на 1, повторная или
-- старая команда (seq <= последнего) игнорируется — это защита от повтора. Для сети: diplomacy.onCommand(fn) отдаёт
-- каждую локальную команду транспорту, на другой стороне её применяет diplomacy.apply(cmd). Время — только игровое
-- (native.GetGameTime), os.clock не используется. Отпечаток diplomacy.fingerprint() попадает в Desync Watchdog.
--
-- Сторона: изменения — server/shared; чтение (get/canAttack/state/journal/hash) — везде. Игроки — индексы 0..15.

diplomacy = {}

local MAX_PLAYER = 15
local JOURNAL_MAX = 256
local EVENT_CHAIN_MAX = 64

local RELATIONS = { ally = true, neutral = true, war = true }

local explicit = {}      -- [a][b] = "ally"|"neutral"|"war": явные правила (a смотрит на b)
local truces = {}        -- ["a:b" (a<b)] = { a, b, startAt, untilAt, prevAB, prevBA, after, showAsAlly, prevVision, ... }
local vision = {}        -- [a][b] = true: a делится зрением с b
local control = {}       -- [a][b] = true: a делится управлением с b
local seqLast = 0
local journal = {}
local listeners = {}     -- { id, fn, owner }
local listenerSeq = 0
local commandHook = nil
local teamCache = nil
local subs = {}          -- подписки на события шины: [name] = id
local guards = { orders = nil, damage = false, playerOrders = false }
-- Подписки партии: reset() снимает ТОЛЬКО их. Жизненный цикл (game.end/menu/start) и save.loaded живут до выгрузки мода:
-- иначе после первого выхода в меню сброс больше не срабатывает, а сейв перестаёт грузиться.
local GAME_SUBS = { "unit.order", "player.order", "unit.damage", "unit.damage.guard", "game.tick" }
local counters = { orderBlocked = 0, damageBlocked = 0, damageRefunded = 0, canceled = 0 }
local queue, emitting = {}, false
local storeLink = nil
local lifecycle      -- подписки game.start/end/menu; определена ниже (busOn)

-- ───── служебное ─────────────────────────────────────────────────────────

local function now()
    local n = rawget(_ENV, "native")
    if type(n) == "table" and type(n.GetGameTime) == "function" then
        local ok, v = pcall(n.GetGameTime)
        if ok and type(v) == "number" and v == v then return v end
    end
    return 0
end

local function logLine(level, text)
    local l = rawget(_ENV, "log")
    if type(l) == "table" and type(l[level]) == "function" then pcall(l[level], "diplomacy: " .. text) end
end

local function needAuthority(where)
    if not game or not game.exec then
        error("diplomacy." .. where .. ": only server/shared scripts can change relations", 3)
    end
end

local function player(p, where, name)
    local n = math.tointeger(tonumber(p))
    if not n or n < 0 or n > MAX_PLAYER then
        error(("diplomacy.%s: %s must be a player index 0..%d"):format(where, name or "player", MAX_PLAYER), 3)
    end
    return n
end

local function relationName(r, where)
    if not RELATIONS[r] then
        error("diplomacy." .. where .. ": relation must be 'ally', 'neutral' or 'war'", 3)
    end
    return r
end

-- Цели: число или список -> отсортированный список без повторов (порядок обхода одинаков на всех машинах).
local function targetList(b, a, where)
    local list = type(b) == "table" and b or { b }
    local out, seen = {}, {}
    for _, v in ipairs(list) do
        local n = player(v, where, "target")
        if n == a then error("diplomacy." .. where .. ": a player cannot have relations with itself", 3) end
        if not seen[n] then
            seen[n] = true
            out[#out + 1] = n
        end
    end
    if #out == 0 then error("diplomacy." .. where .. ": at least one target player is required", 3) end
    table.sort(out)
    return out
end

local function pairKey(a, b)
    if a > b then a, b = b, a end
    return a .. ":" .. b
end

local function sub(t, a)
    local x = t[a]
    if not x then
        x = {}
        t[a] = x
    end
    return x
end

-- Команда игрока из team (кэш на партию): одинаковая team -> союз, иначе война.
local function teamOf(p)
    if not teamCache then
        local cache = {}
        local pl = rawget(_ENV, "players")
        if type(pl) == "table" and type(pl.list) == "function" then
            local ok, list = pcall(pl.list)
            if ok and type(list) == "table" then
                for _, slot in ipairs(list) do
                    if type(slot) == "table" and slot.index ~= nil then cache[slot.index] = slot.team end
                end
            end
        end
        if next(cache) == nil then return nil end -- вне партии не запоминаем «пусто»
        teamCache = cache
        lifecycle()
    end
    return teamCache[p]
end

local function defaultRelation(a, b)
    local ta, tb = teamOf(a), teamOf(b)
    if ta ~= nil and ta == tb then return "ally" end
    return "war"
end

local function truceActive(t, at)
    return t.untilAt == nil or at < t.untilAt
end

local function activeTruce(a, b, at)
    local t = truces[pairKey(a, b)]
    if t and truceActive(t, at or now()) then return t end
end

-- ───── подписки на шину событий ─────────────────────────────────────────

local function busOn(name, fn)
    local ev = rawget(_ENV, "events")
    if type(ev) ~= "table" or type(ev.on) ~= "function" then return end
    if subs[name] then return end
    local ok, id = pcall(ev.on, name, fn)
    if ok then subs[name] = id or true end
end

local function busOff(name)
    local ev = rawget(_ENV, "events")
    local id = subs[name]
    subs[name] = nil
    if id and type(ev) == "table" and type(ev.off) == "function" then pcall(ev.off, id) end
end

-- ───── события ───────────────────────────────────────────────────────────

local function dispatch(ev)
    for _, l in ipairs(listeners) do
        local ok, err = pcall(l.fn, ev)
        if not ok then logLine("error", "onChange callback failed: " .. tostring(err)) end
    end
end

-- Очередь вместо рекурсии: callback может сам вызвать set — его события пойдут после текущих, не вложенно.
local function drain()
    if emitting then return end
    emitting = true
    local handled = 0
    while #queue > 0 do
        local e = table.remove(queue, 1)
        handled = handled + 1
        if handled > EVENT_CHAIN_MAX then
            logLine("error", "onChange chain is longer than " .. EVENT_CHAIN_MAX .. " events, dropped " .. (#queue + 1))
            queue = {}
            break
        end
        dispatch(e)
    end
    emitting = false
end

-- diplomacy.onChange(fn [, opts]): подписаться на смену отношений. opts.owner — метка для diplomacy.offOwner.
-- fn(ev): ev = { a, b, old, new, reason ("set"|"truce"|"truceEnd"|"expire"|"restore"), seq, tick, duration }.
-- Возврат: id подписки. Ошибка внутри fn глушится (pcall + лог). Сторона: везде.
function diplomacy.onChange(fn, opts)
    if type(fn) ~= "function" then error("diplomacy.onChange: function expected", 2) end
    listenerSeq = listenerSeq + 1
    listeners[#listeners + 1] = { id = listenerSeq, fn = fn, owner = type(opts) == "table" and opts.owner or nil }
    return listenerSeq
end

-- diplomacy.offChange(id): снять подписку. Возврат: true, если была.
function diplomacy.offChange(id)
    for i, l in ipairs(listeners) do
        if l.id == id then
            table.remove(listeners, i)
            return true
        end
    end
    return false
end

-- diplomacy.offOwner(owner): снять все подписки с этой меткой (выгрузка мода, .reload). Возврат: сколько снято.
function diplomacy.offOwner(owner)
    local n = 0
    for i = #listeners, 1, -1 do
        if listeners[i].owner == owner then
            table.remove(listeners, i)
            n = n + 1
        end
    end
    return n
end

-- diplomacy.onCommand(fn): сюда приходит каждая ЛОКАЛЬНАЯ команда (до применения) — транспорт отправляет её по сети /
-- пишет в сетевой журнал. nil снимает. Одна функция на всех: повторный вызов заменяет прежнюю.
function diplomacy.onCommand(fn)
    if fn ~= nil and type(fn) ~= "function" then error("diplomacy.onCommand: function or nil expected", 2) end
    commandHook = fn
end

-- ───── чтение ────────────────────────────────────────────────────────────

local function relationAt(a, b, at)
    if a == b then return "self" end
    local t = activeTruce(a, b, at)
    if t then return t.showAsAlly and "ally" or "truce" end
    local x = explicit[a] and explicit[a][b]
    return x or defaultRelation(a, b)
end

-- diplomacy.get(a, b): отношение a к b. Возврат: "ally" | "neutral" | "war" | "truce" | "self".
-- Перемирие с showAsAlly (по умолчанию) читается как "ally". Сторона: везде. Ошибки: индекс игрока.
function diplomacy.get(a, b)
    return relationAt(player(a, "get", "a"), player(b, "get", "b"), now())
end

-- diplomacy.canAttack(a, b): может ли a атаковать b. false: сам себя, союзник, перемирие. neutral и war — true.
-- Сторона: везде.
function diplomacy.canAttack(a, b)
    local r = diplomacy.get(a, b)
    return not (r == "self" or r == "ally" or r == "truce")
end

-- diplomacy.isHostile(a, b): враг для ИИ (выбор цели): только "war". Нейтральных ИИ сам не атакует. Сторона: везде.
function diplomacy.isHostile(a, b)
    return diplomacy.get(a, b) == "war"
end

-- diplomacy.isAlly(a, b): союзник (ally или перемирие «как союзник»).
function diplomacy.isAlly(a, b)
    local r = diplomacy.get(a, b)
    return r == "ally" or r == "truce"
end

-- diplomacy.state(a, b): подробности: { relation, base, truce, expires, shareVision, shareControl }.
-- base — отношение без учёта перемирия. Сторона: везде.
function diplomacy.state(a, b)
    a, b = player(a, "state", "a"), player(b, "state", "b")
    local at = now()
    local t = activeTruce(a, b, at)
    local base = a == b and "self" or ((explicit[a] and explicit[a][b]) or defaultRelation(a, b))
    return {
        relation = relationAt(a, b, at),
        base = base,
        truce = t ~= nil,
        expires = t and t.untilAt or nil,
        shareVision = (vision[a] and vision[a][b]) or (vision[b] and vision[b][a]) or false,
        shareControl = (control[a] and control[a][b]) or (control[b] and control[b][a]) or false,
    }
end

-- diplomacy.visionShared(a, b) / controlShared(a, b): открыт ли общий туман/контроль между a и b (в любую сторону
-- или по перемирию). Только флаги: раскрытие тумана и передачу управления выполняет движок.
function diplomacy.visionShared(a, b)
    return diplomacy.state(a, b).shareVision and true or false
end
function diplomacy.controlShared(a, b)
    return diplomacy.state(a, b).shareControl and true or false
end

-- diplomacy.refreshTeams(): забыть кэш команд (после смены team в лобби). Сторона: везде.
function diplomacy.refreshTeams()
    teamCache = nil
end

-- ───── защита ────────────────────────────────────────────────────────────

local function ownerOf(h)
    local o = rawget(_ENV, "objects")
    if type(o) ~= "table" then return nil end
    if type(o.get) == "function" then
        local ok, v = pcall(o.get, h, "pl")
        if ok and math.tointeger(tonumber(v)) then return math.tointeger(tonumber(v)) end
    end
    if type(o.read) == "function" then
        local ok, r = pcall(o.read, h)
        if ok and type(r) == "table" and math.tointeger(tonumber(r.pl)) then return math.tointeger(tonumber(r.pl)) end
    end
    return nil
end

-- diplomacy.checkDamage(attacker, target): true, если урон между этими объектами запрещён (союзник, перемирие,
-- свои). attacker/target — хендлы. Это функция «защиты перед применением урона»: её зовёт C++-гард или мод в
-- своём коде нанесения урона (weapon.*, abilities). Считает blocked-счётчик. Сторона: везде.
function diplomacy.checkDamage(attacker, target)
    local pa, pt = ownerOf(attacker), ownerOf(target)
    if pa == nil or pt == nil or pa == pt then return false end
    if pa > MAX_PLAYER or pt > MAX_PLAYER or pa < 0 or pt < 0 then return false end
    if diplomacy.canAttack(pa, pt) then return false end
    counters.damageBlocked = counters.damageBlocked + 1
    return true
end

-- diplomacy.checkOrder(handle, kind, target): true, если приказ юниту handle нападать на объект target запрещён.
-- kind — type из unit.order ("attackobj"); другие типы не блокируются. Сторона: везде.
function diplomacy.checkOrder(handle, kind, target)
    if kind ~= "attackobj" and kind ~= "attack" then return false end
    if not target or target == 0 then return false end
    local pa, pt = ownerOf(handle), ownerOf(target)
    if pa == nil or pt == nil or pa == pt then return false end
    if pa < 0 or pa > MAX_PLAYER or pt < 0 or pt > MAX_PLAYER then return false end
    if diplomacy.canAttack(pa, pt) then return false end
    counters.orderBlocked = counters.orderBlocked + 1
    return true
end

local function installGuards()
    if guards.orders ~= false then
        busOn("unit.order", function(_, handle, kind, target)
            if guards.orders == false then return end
            local ok, blocked = pcall(diplomacy.checkOrder, handle, kind, target)
            if ok and blocked then return true end
        end)
    end
    -- player.order — только по просьбе (guard{ playerOrders = true }). Событие приходит на ОДНОЙ машине и без юнита;
    -- решение берётся по players.me() этой машины, то есть это локальный фильтр клика (приказ ещё не ушёл ни в игру,
    -- ни в сеть), а не часть симуляции. Настоящая защита — unit.order выше: он есть на каждой машине и знает юнита.
    if guards.orders ~= false and guards.playerOrders then
        busOn("player.order", function(_, order)
            if guards.orders == false or not guards.playerOrders or type(order) ~= "table" then return end
            if order.kind ~= "attack" or not order.target then return end
            local pl = rawget(_ENV, "players")
            local me = nil
            if type(pl) == "table" and type(pl.me) == "function" then
                local okMe, v = pcall(pl.me)
                if okMe then me = math.tointeger(tonumber(v)) end
            end
            local pt = ownerOf(order.target)
            if me and pt and me ~= pt and me >= 0 and me <= MAX_PLAYER and pt >= 0 and pt <= MAX_PLAYER
                and not diplomacy.canAttack(me, pt) then
                counters.orderBlocked = counters.orderBlocked + 1
                return true
            end
        end)
    else
        busOff("player.order")
    end
    if guards.damage == "refund" then
        busOn("unit.damage", function(_, attacker, target, damage)
            if guards.damage ~= "refund" or not game.exec then return end
            local ok, blocked = pcall(diplomacy.checkDamage, attacker, target)
            if not ok or not blocked then return end
            damage = tonumber(damage)
            if not damage or damage <= 0 then return end
            local o = rawget(_ENV, "objects")
            local hpOk, hp = pcall(o.get, target, "hp")
            if hpOk and tonumber(hp) then
                local st = rawget(_ENV, "state")
                local wr = pcall(st.set, "obj(" .. tostring(target) .. ").hp", tonumber(hp) + damage)
                if wr then counters.damageRefunded = counters.damageRefunded + 1 end
            end
        end)
    else
        busOff("unit.damage")
    end
    -- damage = "block": настоящая отмена удара в точке нанесения урона (начало _misc_DoDamage, core/ScriptPatch.cpp).
    -- Решение зависит только от состояния diplomacy, которое в shared-коде одинаково на всех машинах. Пока нет ни явных
    -- правил, ни перемирий, обработчик отвечает false сразу: союзы «по команде» из лобби игра и так не бьёт.
    if guards.damage == "block" then
        busOn("unit.damage.guard", function(_, attacker, target)
            if guards.damage ~= "block" then return false end
            if next(explicit) == nil and next(truces) == nil then return false end
            local ok, blocked = pcall(diplomacy.checkDamage, attacker, target)
            return ok and blocked == true
        end)
    else
        busOff("unit.damage.guard")
    end
end

-- diplomacy.guard([opts]): включить/выключить защиту. opts: orders = true|false (по умолчанию включается сама при первом
-- изменении отношений), damage = "block"|"refund"|false ("block" — удар между не воюющими сторонами отменяется до
-- применения урона, нужен модлоадер со стражем урона; "refund" — компенсация: возвращает hp уже после удара; по
-- умолчанию выключено). Без аргумента — вернуть текущие настройки и счётчики. Сторона: server/shared.
function diplomacy.guard(opts)
    if opts == nil then
        return { orders = guards.orders ~= false, damage = guards.damage, playerOrders = guards.playerOrders and true or false,
                 orderBlocked = counters.orderBlocked, damageBlocked = counters.damageBlocked,
                 damageRefunded = counters.damageRefunded, canceled = counters.canceled }
    end
    needAuthority("guard")
    if type(opts) ~= "table" then error("diplomacy.guard: options table expected", 2) end
    if opts.orders ~= nil then guards.orders = opts.orders and true or false end
    if opts.playerOrders ~= nil then guards.playerOrders = opts.playerOrders and true or false end
    if opts.damage ~= nil then
        if opts.damage ~= false and opts.damage ~= "refund" and opts.damage ~= "block" then
            error("diplomacy.guard: damage must be 'block', 'refund' or false", 2)
        end
        guards.damage = opts.damage
    end
    installGuards()
    if guards.orders == false then
        busOff("unit.order")
        busOff("player.order")
    end
end

-- Отмена уже отданных приказов атаки между a и b (объект a целит в b или наоборот). Один обход при смене отношений.
local function cancelAttacks(a, b)
    local o, ord = rawget(_ENV, "objects"), rawget(_ENV, "orders")
    if type(o) ~= "table" or type(ord) ~= "table" or type(o.list) ~= "function" or type(o.get) ~= "function"
        or type(ord.cancel) ~= "function" then
        return 0
    end
    if not (game.isInGame and game.isInGame()) then return 0 end
    local n = 0
    for _, side in ipairs({ { a, b }, { b, a } }) do
        local ok, list = pcall(o.list, side[1])
        if ok and type(list) == "table" then
            for _, h in ipairs(list) do
                local okT, tgt = pcall(o.get, h, "trghnd")
                tgt = okT and math.tointeger(tonumber(tgt)) or nil
                if tgt and tgt ~= 0 and ownerOf(tgt) == side[2] then
                    if pcall(ord.cancel, h) then n = n + 1 end
                end
            end
        end
    end
    counters.canceled = counters.canceled + n
    return n
end

-- ───── применение команд ─────────────────────────────────────────────────

local function record(cmd, extra)
    local e = { seq = cmd.seq, tick = cmd.tick, kind = cmd.kind, a = cmd.a, relation = cmd.relation }
    e.targets = {}
    for i, v in ipairs(cmd.targets or {}) do e.targets[i] = v end
    if extra then for k, v in pairs(extra) do e[k] = v end end
    journal[#journal + 1] = e
    while #journal > JOURNAL_MAX do table.remove(journal, 1) end
    logLine("info", ("#%d t=%.2f %s %d -> %s %s"):format(cmd.seq, cmd.tick or 0, cmd.kind, cmd.a,
        table.concat(e.targets, ","), tostring(cmd.relation or "")))
end

-- Вид отношений до/после — для события; пишем только если a->b реально изменилось.
local pending = {}   -- события команды: уходят подписчикам, когда состояние команды применено целиком

local function changed(ev, cmd, a, b, old, new, reason)
    if old == new then return end
    pending[#pending + 1] = { a = a, b = b, old = old, new = new, reason = reason, seq = cmd.seq, tick = cmd.tick,
                              duration = cmd.duration }
    ev.n = ev.n + 1
end

local function flush()
    local list = pending
    pending = {}
    for _, e in ipairs(list) do queue[#queue + 1] = e end
    drain()
end

lifecycle = function()
    busOn("game.end", function() diplomacy.reset() end)
    busOn("game.menu", function() diplomacy.reset() end)
    busOn("game.start", function() teamCache = nil end)
end

local function ensureLifecycle()
    lifecycle()
    if guards.orders ~= false or guards.damage then installGuards() end
end

local function ensureTick()
    if next(truces) == nil then
        busOff("game.tick")
        return
    end
    busOn("game.tick", function() diplomacy.update() end)
end

-- Закончить перемирие: вернуть прежние явные правила (или after), закрыть зрение, открытое перемирием, и сообщить
-- про обе стороны пары. Возврат: число событий.
local function endTruceNow(t, reason, cmd)
    truces[pairKey(t.a, t.b)] = nil
    local a, b = t.a, t.b
    local was = t.showAsAlly and "ally" or "truce"
    if t.after then
        sub(explicit, a)[b] = t.after
        sub(explicit, b)[a] = t.after
    else
        sub(explicit, a)[b] = t.prevAB or nil
        sub(explicit, b)[a] = t.prevBA or nil
    end
    if t.openedVision then
        sub(vision, a)[b] = nil
        sub(vision, b)[a] = nil
    end
    local ev = { n = 0 }
    changed(ev, cmd, a, b, was, relationAt(a, b, now()), reason)
    changed(ev, cmd, b, a, was, relationAt(b, a, now()), reason)
    return ev.n
end

-- Применить команду. Возврат: true, либо false и причина ("duplicate", ...). Не кидает на плохие данные удалённых
-- команд — возвращает false, "bad command: ...".
local function applyCommand(cmd)
    if type(cmd) ~= "table" or type(cmd.seq) ~= "number" or type(cmd.kind) ~= "string" then
        return false, "bad command: kind and seq are required"
    end
    if cmd.seq <= seqLast then return false, "duplicate" end
    seqLast = cmd.seq
    ensureLifecycle()
    local a = math.tointeger(cmd.a)
    if not a or a < 0 or a > MAX_PLAYER then return false, "bad command: player a" end
    local ev = { n = 0 }
    local targets = {}
    for _, v in ipairs(cmd.targets or {}) do
        local n = math.tointeger(v)
        if not n or n < 0 or n > MAX_PLAYER or n == a then return false, "bad command: target" end
        targets[#targets + 1] = n
    end
    table.sort(targets)
    cmd.targets = targets
    local at = cmd.tick or now()

    if cmd.kind == "set" then
        if not RELATIONS[cmd.relation] then return false, "bad command: relation" end
        for _, b in ipairs(targets) do
            -- Явное правило отменяет перемирие пары: иначе «set war» во время перемирия молча бы не действовал.
            local t = truces[pairKey(a, b)]
            if t then endTruceNow(t, "set", cmd) end
            local oldAB, oldBA = relationAt(a, b, at), relationAt(b, a, at)
            sub(explicit, a)[b] = cmd.relation
            if not cmd.asymmetric then sub(explicit, b)[a] = cmd.relation end
            changed(ev, cmd, a, b, oldAB, relationAt(a, b, at), "set")
            if not cmd.asymmetric then changed(ev, cmd, b, a, oldBA, relationAt(b, a, at), "set") end
            if cmd.relation == "ally" and cmd.cancelQueuedAttacks ~= false then cancelAttacks(a, b) end
        end
    elseif cmd.kind == "truce" then
        for _, b in ipairs(targets) do
            local old = truces[pairKey(a, b)]
            if old then endTruceNow(old, "truceEnd", cmd) end
            local oldAB, oldBA = relationAt(a, b, at), relationAt(b, a, at)
            local t = {
                a = math.min(a, b), b = math.max(a, b), startAt = at,
                untilAt = cmd.duration and (at + cmd.duration) or nil,
                prevAB = (explicit[math.min(a, b)] or {})[math.max(a, b)],
                prevBA = (explicit[math.max(a, b)] or {})[math.min(a, b)],
                after = cmd.after, showAsAlly = cmd.showAsAlly ~= false,
            }
            truces[pairKey(a, b)] = t
            if cmd.shareVision then
                local already = (vision[a] and vision[a][b]) or (vision[b] and vision[b][a])
                if not already then
                    sub(vision, a)[b] = true
                    sub(vision, b)[a] = true
                    t.openedVision = true
                end
            end
            changed(ev, cmd, a, b, oldAB, relationAt(a, b, at), "truce")
            changed(ev, cmd, b, a, oldBA, relationAt(b, a, at), "truce")
            if cmd.cancelQueuedAttacks ~= false then cancelAttacks(a, b) end
        end
        ensureTick()
    elseif cmd.kind == "endTruce" then
        for _, b in ipairs(targets) do
            local t = truces[pairKey(a, b)]
            if t then endTruceNow(t, "truceEnd", cmd) end
        end
        ensureTick()
    elseif cmd.kind == "vision" or cmd.kind == "control" then
        local store = cmd.kind == "vision" and vision or control
        for _, b in ipairs(targets) do
            sub(store, a)[b] = cmd.value and true or nil
            if not cmd.oneWay then sub(store, b)[a] = cmd.value and true or nil end
        end
    else
        return false, "bad command: unknown kind '" .. cmd.kind .. "'"
    end
    record(cmd)
    if storeLink then diplomacy.save() end
    flush()
    return true
end

-- diplomacy.apply(cmd): применить команду, пришедшую из сети/журнала. Повтор (seq <= последнего) отбрасывается:
-- возврат false, "duplicate". Сторона: server/shared.
function diplomacy.apply(cmd)
    needAuthority("apply")
    return applyCommand(cmd)
end

local function issue(kind, a, targets, fields)
    local cmd = { kind = kind, seq = seqLast + 1, tick = now(), source = fields.source or a, a = a, targets = targets }
    for k, v in pairs(fields) do cmd[k] = v end
    if commandHook then
        local ok, err = pcall(commandHook, cmd)
        if not ok then logLine("error", "onCommand hook failed: " .. tostring(err)) end
    end
    local ok, why = applyCommand(cmd)
    if not ok then return false, why end
    return true, cmd
end

-- diplomacy.set(a, b, relation [, opts]): задать отношение. b — игрок или список игроков. relation: "ally"|"neutral"|"war".
-- opts: asymmetric = true (только a->b), cancelQueuedAttacks = false (не отменять уже отданные атаки при союзе),
-- source = индекс инициатора (для журнала). Явное правило отменяет перемирие этой пары.
-- Возврат: true, cmd. Сторона: server/shared. Ошибки: игрок вне 0..15, a == b, relation не из списка.
function diplomacy.set(a, b, relation, opts)
    needAuthority("set")
    a = player(a, "set", "a")
    local targets = targetList(b, a, "set")
    relationName(relation, "set")
    opts = type(opts) == "table" and opts or {}
    return issue("set", a, targets, { relation = relation, asymmetric = opts.asymmetric and true or nil,
        cancelQueuedAttacks = opts.cancelQueuedAttacks, source = opts.source })
end

-- diplomacy.truce(a, b [, opts]): перемирие. opts: duration (сек. игрового времени; нет — бессрочно), shareVision,
-- showAsAlly (по умолчанию true: get() отдаёт "ally"), cancelQueuedAttacks (по умолчанию true), after ("ally"|"neutral"|
-- "war" — во что перейти по окончании; по умолчанию возвращается прежнее). Возврат: true, cmd. Сторона: server/shared.
function diplomacy.truce(a, b, opts)
    needAuthority("truce")
    a = player(a, "truce", "a")
    local targets = targetList(b, a, "truce")
    opts = type(opts) == "table" and opts or {}
    local duration
    if opts.duration ~= nil then
        duration = tonumber(opts.duration)
        if not duration or duration ~= duration or duration <= 0 then
            error("diplomacy.truce: duration must be a positive number of seconds", 2)
        end
    end
    if opts.after ~= nil then relationName(opts.after, "truce") end
    return issue("truce", a, targets, { duration = duration, shareVision = opts.shareVision and true or nil,
        showAsAlly = opts.showAsAlly ~= false, cancelQueuedAttacks = opts.cancelQueuedAttacks,
        after = opts.after, source = opts.source })
end

-- diplomacy.endTruce(a, b): закончить перемирие досрочно. Возврат: true, cmd. Сторона: server/shared.
function diplomacy.endTruce(a, b)
    needAuthority("endTruce")
    a = player(a, "endTruce", "a")
    return issue("endTruce", a, targetList(b, a, "endTruce"), {})
end

-- diplomacy.shareVision(a, b, on [, oneWay]) / shareControl(...): флаг общего тумана / общего контроля. По умолчанию
-- в обе стороны; oneWay = true — только a делится с b. Сам туман и управление — работа движка (см. отчёт).
function diplomacy.shareVision(a, b, on, oneWay)
    needAuthority("shareVision")
    a = player(a, "shareVision", "a")
    return issue("vision", a, targetList(b, a, "shareVision"), { value = on and true or false, oneWay = oneWay and true or nil })
end
function diplomacy.shareControl(a, b, on, oneWay)
    needAuthority("shareControl")
    a = player(a, "shareControl", "a")
    return issue("control", a, targetList(b, a, "shareControl"), { value = on and true or false, oneWay = oneWay and true or nil })
end

-- diplomacy.update([at]): закончить перемирия, срок которых вышел. Зовётся сама на game.tick, пока перемирия есть;
-- в тестах и вручную можно передать время. Возврат: число закончившихся. Сторона: server/shared.
function diplomacy.update(at)
    if not game or not game.exec then return 0 end
    at = at or now()
    local due = {}
    for key, t in pairs(truces) do
        if t.untilAt and at >= t.untilAt then due[#due + 1] = key end
    end
    table.sort(due)
    local n = 0
    for _, key in ipairs(due) do
        local t = truces[key]
        if t then
            local cmd = { kind = "expire", seq = seqLast, tick = at, a = t.a, targets = { t.b } }
            endTruceNow(t, "expire", cmd)
            record(cmd)
            n = n + 1
        end
    end
    if n > 0 then
        ensureTick()
        if storeLink then diplomacy.save() end
        flush()
    end
    return n
end

-- ───── журнал, отпечаток, сохранение ────────────────────────────────────

-- diplomacy.journal([n]): последние n команд (по умолчанию все): { seq, tick, kind, a, targets, relation }.
function diplomacy.journal(n)
    local out = {}
    local from = 1
    if n then from = math.max(1, #journal - n + 1) end
    for i = from, #journal do
        local e = journal[i]
        local c = {}
        for k, v in pairs(e) do c[k] = v end
        out[#out + 1] = c
    end
    return out
end

local function sortedPairs(t)
    local out = {}
    for a = 0, MAX_PLAYER do
        local row = t[a]
        if row then
            for b = 0, MAX_PLAYER do
                if row[b] then out[#out + 1] = { a, b, row[b] } end
            end
        end
    end
    return out
end

-- diplomacy.hash(): детерминированная строка состояния (для журнала и сверки двух машин). Без float и без
-- порядка pairs: тот же результат у всех при одинаковых командах. Сторона: везде.
function diplomacy.hash()
    -- настройки защиты в отпечатке: если у одной машины защита приказов включена, а у другой нет, это рассинхрон
    local parts = { "s" .. seqLast, ("g%d%s%d"):format(guards.orders ~= false and 1 or 0, guards.damage == "refund" and "r" or guards.damage == "block" and "b" or "-",
        guards.playerOrders and 1 or 0) }
    for _, e in ipairs(sortedPairs(explicit)) do parts[#parts + 1] = ("r%d>%d=%s"):format(e[1], e[2], e[3]) end
    local keys = {}
    for k in pairs(truces) do keys[#keys + 1] = k end
    table.sort(keys)
    for _, k in ipairs(keys) do
        local t = truces[k]
        parts[#parts + 1] = ("t%s/%s/%s/%s/%s"):format(k, t.untilAt and math.floor(t.untilAt * 1000 + 0.5) or "inf",
            t.showAsAlly and 1 or 0, t.after or "-", (t.prevAB or "-") .. (t.prevBA or "-"))
    end
    for _, e in ipairs(sortedPairs(vision)) do parts[#parts + 1] = ("v%d>%d"):format(e[1], e[2]) end
    for _, e in ipairs(sortedPairs(control)) do parts[#parts + 1] = ("c%d>%d"):format(e[1], e[2]) end
    return table.concat(parts, ";")
end

-- diplomacy.fingerprint(): hash() свёрнутый в 32-битное целое — кладётся в отпечаток builtin/desync_watchdog.
function diplomacy.fingerprint()
    local text = diplomacy.hash()
    local h = 2166136261
    for i = 1, #text do
        h = ((h ~ text:byte(i)) * 16777619) & 0xFFFFFFFF
    end
    return h
end

-- diplomacy.snapshot(): всё состояние простыми таблицами — для сейва. diplomacy.restore(snap) возвращает его.
function diplomacy.snapshot()
    local snap = { seq = seqLast, rel = {}, truces = {}, vision = {}, control = {} }
    for _, e in ipairs(sortedPairs(explicit)) do snap.rel[#snap.rel + 1] = { e[1], e[2], e[3] } end
    local keys = {}
    for k in pairs(truces) do keys[#keys + 1] = k end
    table.sort(keys)
    for _, k in ipairs(keys) do
        local t = truces[k]
        snap.truces[#snap.truces + 1] = { a = t.a, b = t.b, startAt = t.startAt, untilAt = t.untilAt, prevAB = t.prevAB,
            prevBA = t.prevBA, after = t.after, showAsAlly = t.showAsAlly, openedVision = t.openedVision }
    end
    for _, e in ipairs(sortedPairs(vision)) do snap.vision[#snap.vision + 1] = { e[1], e[2] } end
    for _, e in ipairs(sortedPairs(control)) do snap.control[#snap.control + 1] = { e[1], e[2] } end
    return snap
end

function diplomacy.restore(snap)
    if type(snap) ~= "table" then return false, "snapshot expected" end
    explicit, truces, vision, control = {}, {}, {}, {}
    seqLast = math.tointeger(snap.seq) or 0
    for _, r in ipairs(snap.rel or {}) do
        if RELATIONS[r[3]] then sub(explicit, r[1])[r[2]] = r[3] end
    end
    for _, t in ipairs(snap.truces or {}) do
        truces[pairKey(t.a, t.b)] = { a = t.a, b = t.b, startAt = t.startAt, untilAt = t.untilAt, prevAB = t.prevAB,
            prevBA = t.prevBA, after = t.after, showAsAlly = t.showAsAlly ~= false, openedVision = t.openedVision }
    end
    for _, v in ipairs(snap.vision or {}) do sub(vision, v[1])[v[2]] = true end
    for _, v in ipairs(snap.control or {}) do sub(control, v[1])[v[2]] = true end
    ensureLifecycle()
    ensureTick()
    return true
end

local function encode(snap)
    local out = { "v1", "s" .. snap.seq }
    for _, r in ipairs(snap.rel) do out[#out + 1] = ("r,%d,%d,%s"):format(r[1], r[2], r[3]) end
    for _, t in ipairs(snap.truces) do
        out[#out + 1] = ("t,%d,%d,%s,%s,%s,%s,%s,%s,%d"):format(t.a, t.b, tostring(t.startAt or 0), tostring(t.untilAt or "-"),
            t.prevAB or "-", t.prevBA or "-", t.after or "-", t.showAsAlly and "1" or "0", t.openedVision and 1 or 0)
    end
    for _, v in ipairs(snap.vision) do out[#out + 1] = ("v,%d,%d"):format(v[1], v[2]) end
    for _, v in ipairs(snap.control) do out[#out + 1] = ("c,%d,%d"):format(v[1], v[2]) end
    return table.concat(out, "\n")
end

local function decode(text)
    if type(text) ~= "string" or text:sub(1, 2) ~= "v1" then return nil end
    local snap = { seq = 0, rel = {}, truces = {}, vision = {}, control = {} }
    for line in text:gmatch("[^\n]+") do
        local f = {}
        for part in line:gmatch("[^,]+") do f[#f + 1] = part end
        local function dash(s) return s ~= "-" and s or nil end
        if line:sub(1, 1) == "s" then
            snap.seq = math.tointeger(tonumber(line:sub(2))) or 0
        elseif f[1] == "r" then
            snap.rel[#snap.rel + 1] = { tonumber(f[2]), tonumber(f[3]), f[4] }
        elseif f[1] == "t" then
            snap.truces[#snap.truces + 1] = { a = tonumber(f[2]), b = tonumber(f[3]), startAt = tonumber(f[4]),
                untilAt = tonumber(f[5]), prevAB = dash(f[6]), prevBA = dash(f[7]), after = dash(f[8]),
                showAsAlly = f[9] == "1", openedVision = f[10] == "1" }
        elseif f[1] == "v" then
            snap.vision[#snap.vision + 1] = { tonumber(f[2]), tonumber(f[3]) }
        elseif f[1] == "c" then
            snap.control[#snap.control + 1] = { tonumber(f[2]), tonumber(f[3]) }
        end
    end
    return snap
end

-- diplomacy.link(savedata): хранить отношения в savedata мода (живёт внутри сейвов). После link состояние пишется
-- при каждом изменении (server/shared), а diplomacy.load() читает его после загрузки сейва (событие save.loaded
-- подписывается само). Один раз в точке входа мода: diplomacy.link(savedata).
function diplomacy.link(s)
    if type(s) ~= "table" or type(s.get) ~= "function" or type(s.set) ~= "function" then
        error("diplomacy.link: pass mod savedata", 2)
    end
    storeLink = s
    busOn("save.loaded", function() diplomacy.load() end)
end

-- diplomacy.save(): записать состояние в связанный savedata. Возврат: true или false, причина.
function diplomacy.save()
    if not storeLink then return false, "call diplomacy.link(savedata) first" end
    if not game or not game.exec then return false, "only server/shared scripts can save" end
    storeLink.set("diplomacy", encode(diplomacy.snapshot()))
    return true
end

-- diplomacy.load(): прочитать состояние из savedata. Возврат: true или false, причина. Событий onChange не шлёт.
function diplomacy.load()
    if not storeLink then return false, "call diplomacy.link(savedata) first" end
    local snap = decode(storeLink.get("diplomacy"))
    if not snap then return false, "no saved diplomacy" end
    return diplomacy.restore(snap)
end

-- diplomacy.reset(): забыть всё (конец партии, переход в меню, .reload). Подписки onChange остаются — они чужие.
-- Сторона: везде.
function diplomacy.reset()
    explicit, truces, vision, control = {}, {}, {}, {}
    seqLast, journal, teamCache = 0, {}, nil
    queue, emitting, pending = {}, false, {}
    counters = { orderBlocked = 0, damageBlocked = 0, damageRefunded = 0, canceled = 0 }
    for _, name in ipairs(GAME_SUBS) do busOff(name) end
end
