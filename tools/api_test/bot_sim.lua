-- Мини-RTS для проверки ИИ-командира без игры: два-три игрока, здания, очереди производства, добыча, бой.
-- Не повторяет Cossacks 3 — повторяет ИНТЕРФЕЙС, через который бот видит мир (bot.world), и достаточно
-- правил, чтобы поведение бота проверялось по результату: растёт ли армия, нападает ли, обороняется ли,
-- отступает ли, не рассинхронизируется ли.
--
--   local sim = dofile("bot_sim.lua")
--   local world = sim.new{ seed = 1, players = { {team=1, x=100, z=100}, {team=2, x=500, z=500} } }
--   bot.setWorld(world.adapter)
--   world:step(dt)         -- сдвинуть игровое время

local M = {}

local UNITS = {
    pea    = { hp = 40,  dmg = 0,  range = 0,  speed = 5,   build = 4,  price = { food = 40 } },
    pikeman18   = { hp = 110, dmg = 11, range = 3,  speed = 6,   build = 5,  price = { food = 50, gold = 15 } },
    musketeer18 = { hp = 70,  dmg = 18, range = 24, speed = 5.5, build = 6,  price = { food = 60, gold = 35 } },
    dragoon18   = { hp = 105, dmg = 15, range = 3,  speed = 12,  build = 8,  price = { food = 80, gold = 55 } },
    cannon      = { hp = 120, dmg = 55, range = 55, speed = 3,   build = 14, price = { wood = 100, gold = 140 } },
}
local BUILDINGS = {
    cen = { hp = 1500, produce = { "pea" }, price = {}, time = 0 },
    hou = { hp = 400, produce = {}, price = { wood = 100 }, time = 12 },
    bar = { hp = 700, produce = { "pikeman18", "musketeer18" }, price = { wood = 150, gold = 40 }, time = 20 },
    sta = { hp = 700, produce = { "dragoon18" }, price = { wood = 180, gold = 60 }, time = 24 },
    art = { hp = 700, produce = { "cannon" }, price = { wood = 220, gold = 120 }, time = 30 },
    tem = { hp = 500, produce = {}, price = { wood = 120, gold = 100 }, time = 20 },
}
M.UNITS, M.BUILDINGS = UNITS, BUILDINGS

local function dist(ax, az, bx, bz)
    local dx, dz = ax - bx, az - bz
    return math.sqrt(dx * dx + dz * dz)
end

function M.new(cfg)
    local w = { t = 0, objs = {}, nextH = -1, players = {}, log = {}, calls = { build = 0, produce = 0, orders = 0 },
                size = cfg.size or 700, killed = {}, built = {} }

    local function newObj(pl, kind, sid, x, z, extra)
        local o = { h = w.nextH, pl = pl, kind = kind, sid = sid, x = x, z = z }
        w.nextH = w.nextH - 1
        for k, v in pairs(extra or {}) do o[k] = v end
        w.objs[#w.objs + 1] = o
        return o
    end
    w.newObj = newObj

    for i, p in ipairs(cfg.players) do
        local idx = i - 1
        local prefix = p.prefix or "xxx"
        local pl = { index = idx, team = p.team or idx, ai = true, human = false, name = "P" .. idx, prefix = prefix,
                     res = { food = p.food or 600, wood = p.wood or 600, stone = 200, gold = p.gold or 400, iron = 100, coal = 100 },
                     lost = false, home = { x = p.x, z = p.z } }
        w.players[#w.players + 1] = pl
        local cen = newObj(idx, "b", prefix .. "cen", p.x, p.z, { hp = BUILDINGS.cen.hp, maxhp = BUILDINGS.cen.hp, built = true, queue = {} })
        for k = 1, p.workers or 8 do
            local u = UNITS.pea
            newObj(idx, "u", "pea" .. prefix:sub(1, 1), p.x + (k % 4) * 3 - 5, p.z + math.floor(k / 4) * 3 + 8,
                   { hp = u.hp, maxhp = u.hp })
        end
        for sid, n in pairs(p.army or {}) do
            local u = UNITS[sid]
            for k = 1, n do
                newObj(idx, "u", sid, p.x + 10 + (k % 6) * 3, p.z + 20 + math.floor(k / 6) * 3, { hp = u.hp, maxhp = u.hp })
            end
        end
        for _, suffix in ipairs(p.buildings or {}) do
            local def = BUILDINGS[suffix]
            newObj(idx, "b", prefix .. suffix, p.x + 30 + #w.objs % 5 * 14, p.z - 25 - #w.objs % 3 * 14,
                   { hp = def.hp, maxhp = def.hp, built = true, queue = {} })
        end
    end

    local function player(i) return w.players[i + 1] end
    local function stats(sid)
        local base = sid:gsub("^%a%a%a", "")
        if UNITS[sid] then return UNITS[sid] end
        if sid:match("^pea") then return UNITS.pea end
        return UNITS[sid]
    end
    local function bdef(sid) return BUILDINGS[sid:sub(4)] end

    function w:alive(o) return o.hp > 0 end

    -- ── адаптер для bot.setWorld ──
    local A = {}
    w.adapter = A
    function A.time() return w.t end
    function A.players()
        local out = {}
        for _, p in ipairs(w.players) do
            out[#out + 1] = { index = p.index, team = p.team, ai = true, human = false, name = p.name }
        end
        return out
    end
    function A.resources(i) local r = {} for k, v in pairs(player(i).res) do r[k] = v end return r end
    function A.objects(i)
        local units, blds = {}, {}
        for _, o in ipairs(w.objs) do
            if o.pl == i and o.hp > 0 then
                if o.kind == "u" then
                    units[#units + 1] = { h = o.h, sid = o.sid, x = o.x, z = o.z, hp = o.hp }
                else
                    blds[#blds + 1] = { h = o.h, sid = o.sid, x = o.x, z = o.z, hp = o.hp, maxhp = o.maxhp, built = o.built,
                                        queue = #o.queue }
                end
            end
        end
        return { units = units, buildings = blds }
    end
    local function byHandle(h)
        for _, o in ipairs(w.objs) do if o.h == h then return o end end
    end
    function A.produceInfo(bh)
        local b = byHandle(bh)
        if not b then error("no such building") end
        local def = bdef(b.sid)
        local out = {}
        for _, usid in ipairs(def.produce) do
            local sid = usid == "pea" and ("pea" .. b.sid:sub(1, 1)) or usid
            local u = UNITS[usid]
            out[#out + 1] = { sid = sid, available = b.built, price = { food = u.price.food or 0, wood = u.price.wood or 0,
                                                                         stone = 0, gold = u.price.gold or 0, iron = 0, coal = 0 } }
        end
        return out
    end
    function A.produce(bh, sid, n)
        w.calls.produce = w.calls.produce + 1
        local b = byHandle(bh)
        if not b or b.hp <= 0 then error("no such building") end
        local u = stats(sid)
        local p = player(b.pl)
        for _ = 1, n do
            for res, v in pairs(u.price) do
                if p.res[res] < v then error("not enough resources") end
            end
            for res, v in pairs(u.price) do p.res[res] = p.res[res] - v end
            b.queue[#b.queue + 1] = { sid = sid, left = u.build }
        end
        return true
    end
    function A.canPlace(i, sid, x, z)
        if x < 10 or z < 10 or x > w.size - 10 or z > w.size - 10 then return false end
        for _, o in ipairs(w.objs) do
            if o.kind == "b" and o.hp > 0 and dist(o.x, o.z, x, z) < 18 then return false end
        end
        return true
    end
    function A.build(i, sid, x, z, workers)
        w.calls.build = w.calls.build + 1
        local def = bdef(sid)
        if not def then error("unknown building " .. sid) end
        local p = player(i)
        for res, v in pairs(def.price) do
            if p.res[res] < v then error("not enough resources") end
        end
        for res, v in pairs(def.price) do p.res[res] = p.res[res] - v end
        local o = newObj(i, "b", sid, x, z, { hp = def.hp, maxhp = def.hp, built = false, queue = {}, left = def.time })
        w.built[#w.built + 1] = { sid = sid, t = w.t, pl = i }
        return o.h
    end
    function A.order(units, kind, x, z, target)
        w.calls.orders = w.calls.orders + #units
        w.log[#w.log + 1] = string.format("%.1f order %s n=%d %s,%s", w.t, kind, #units, tostring(x and math.floor(x)), tostring(z and math.floor(z)))
        for _, h in ipairs(units) do
            local o = byHandle(h)
            if o and o.hp > 0 then o.order = { kind = kind, x = x, z = z, target = target } end
        end
    end
    function A.rng(name)
        local h = 17
        for k = 1, #name do h = (h * 31 + name:byte(k)) % 2147483647 end
        return rng.new(h + (cfg.seed or 1))
    end
    function A.log(level, msg) w.log[#w.log + 1] = level .. ": " .. msg end

    -- ── симуляция ──
    local function nearestEnemy(o, range, wantBuildings)
        local best, bd
        for _, e in ipairs(w.objs) do
            if e.hp > 0 and e.pl ~= o.pl and player(e.pl).team ~= player(o.pl).team and (wantBuildings or e.kind == "u") then
                local d = dist(o.x, o.z, e.x, e.z)
                if d <= range and (not bd or d < bd) then best, bd = e, d end
            end
        end
        return best, bd
    end

    function w:step(dt)
        self.t = self.t + dt
        -- экономика
        for _, p in ipairs(self.players) do
            local workers = 0
            for _, o in ipairs(self.objs) do if o.pl == p.index and o.hp > 0 and o.sid:match("^pea") then workers = workers + 1 end end
            p.res.food = p.res.food + 0.55 * workers * dt
            p.res.wood = p.res.wood + 0.45 * workers * dt
            p.res.gold = p.res.gold + 0.32 * workers * dt
        end
        -- производство и стройка
        for _, o in ipairs(self.objs) do
            if o.kind == "b" and o.hp > 0 then
                if not o.built then
                    o.left = o.left - dt
                    if o.left <= 0 then o.built = true end
                elseif o.queue[1] then
                    o.queue[1].left = o.queue[1].left - dt
                    if o.queue[1].left <= 0 then
                        local it = table.remove(o.queue, 1)
                        local u = stats(it.sid)
                        newObj(o.pl, "u", it.sid, o.x + (self.nextH % 7), o.z + 14 + (self.nextH % 5), { hp = u.hp, maxhp = u.hp })
                    end
                end
            end
        end
        -- движение и бой
        local snapshot = {}
        for i, o in ipairs(self.objs) do snapshot[i] = o end
        for _, o in ipairs(snapshot) do
            if o.kind == "u" and o.hp > 0 then
                local u = stats(o.sid)
                local ord = o.order
                local target
                if u.dmg > 0 then
                    target = nearestEnemy(o, u.range, false)
                    if not target and ord and (ord.kind == "attackMove" or ord.kind == "attack") then
                        local near, nd = nearestEnemy(o, 28, false)
                        if near and ord.kind == "attackMove" then target = near end
                        if not target and ord.kind == "attackMove" and dist(o.x, o.z, ord.x, ord.z) < 14 then
                            target = nearestEnemy(o, u.range + 10, true)
                        end
                    end
                    if not target and not ord then target = nearestEnemy(o, 22, false) end
                end
                if target and u.dmg > 0 then
                    -- бьём (раз в секунду, равномерно)
                    local d = dist(o.x, o.z, target.x, target.z)
                    if d <= u.range + 1 then
                        o.cool = (o.cool or 0) - dt
                        if o.cool <= 0 then
                            o.cool = 1
                            target.hp = target.hp - u.dmg
                            if target.hp <= 0 then self.killed[#self.killed + 1] = { by = o.pl, sid = target.sid, t = self.t } end
                        end
                    else
                        local dx, dz = target.x - o.x, target.z - o.z
                        local l = math.sqrt(dx * dx + dz * dz)
                        o.x, o.z = o.x + dx / l * u.speed * dt, o.z + dz / l * u.speed * dt
                    end
                elseif ord and (ord.kind == "move" or ord.kind == "attackMove") then
                    local d = dist(o.x, o.z, ord.x, ord.z)
                    if d < 2 then
                        o.order = nil
                    else
                        o.x = o.x + (ord.x - o.x) / d * math.min(d, u.speed * dt)
                        o.z = o.z + (ord.z - o.z) / d * math.min(d, u.speed * dt)
                    end
                end
            end
        end
        -- чистка мёртвых и условия поражения
        local keep = {}
        for _, o in ipairs(self.objs) do if o.hp > 0 then keep[#keep + 1] = o end end
        self.objs = keep
        for _, p in ipairs(self.players) do
            local any = false
            for _, o in ipairs(self.objs) do if o.pl == p.index then any = true break end end
            p.lost = not any
        end
    end

    function w:count(i, pattern)
        local n = 0
        for _, o in ipairs(self.objs) do
            if o.pl == i and o.hp > 0 and (not pattern or o.sid:match(pattern)) then n = n + 1 end
        end
        return n
    end
    function w:army(i)
        local n = 0
        for _, o in ipairs(self.objs) do
            if o.pl == i and o.hp > 0 and o.kind == "u" and not o.sid:match("^pea") then n = n + 1 end
        end
        return n
    end
    return w
end

return M
