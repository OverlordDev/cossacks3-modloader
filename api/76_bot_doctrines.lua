-- Доктрины ботов: готовые стили игры для bot.create(player, { doctrine = "rusher" }).
--
-- Доктрина — таблица параметров. Любую можно взять за основу:
--
--   bot.doctrine("my_turtle", {
--       base = "turtle",                         -- недостающие поля берутся отсюда (по умолчанию "balanced")
--       aggression = 0.1,
--       composition = { ranged = 6, artillery = 3, melee = 2 },
--       build = { { building = "hou", count = 2 }, { building = "bar", count = 2, when = function(b, t) return t > 120 end } },
--   })
--
-- Поля (все необязательные):
--   aggression 0..1       склонность нападать (вес варианта «атака» в utility-выборе)
--   attackRatio           во сколько раз наша армия должна быть сильнее известной вражеской, чтобы атака была «50 на 50»
--   retreatRatio          ниже этого соотношения во время атаки бот отводит войска домой (retreatHold секунд)
--   waveMin, waveGrowth   размер первой волны и прирост к ней за каждые 5 минут игры
--   noAttackBefore        раньше этой секунды игры бот не нападает (рашер — рано, бумер — поздно)
--   squadSize, minSquad   размер отряда; отряды меньше minSquad ждут пополнения у точки сбора
--   workers(t) | число    сколько рабочих держать
--   armyTarget(t) | число сколько бойцов держать (растёт со временем); умножается на armyScale сложности
--   composition           веса ролей: melee, ranged, cavalry, artillery — как делить армию
--   batch, maxQueue       сколько юнитов заказывать за раз и сколько заказов держать в очереди здания
--   productionPerThink    сколько заказов можно отдать за одно мышление
--   homeRadius, rallyDist радиус «своей территории» и вынос точки сбора к врагу
--   targetPick            "nearest" (ближайший враг) или "weakest" (слабейший)
--   build                 порядок строительства: { building = "bar" (суффикс здания нации: cen, hou, bar, sta, art, aca, tem...)
--                         или sid = "точное имя", count = N, when = fn(bot, t), retry = секунд между попытками }
--   decide(bot, ctx)      вернуть "attack"/"defend"/"buildup"/"retreat" — полностью заменить utility-выбор
--   tree                  дерево поведения (73_bt.lua): тикает после решения; контекст — bot.ctx (bot, cx, rng, bb)
--   onThink(bot, ctx)     вызывается каждое мышление

bot.doctrines = bot.doctrines or {}

function bot.doctrineNames()
    local names = {}
    for name in pairs(bot.doctrines) do names[#names + 1] = name end
    table.sort(names)
    return names
end

-- Регистрация или чтение: bot.doctrine("name") → таблица; bot.doctrine("name", def) → зарегистрировать.
function bot.doctrine(name, def)
    if def == nil then return bot.doctrines[name] end
    if type(name) ~= "string" or name == "" then error("bot.doctrine: name must be a non-empty string", 2) end
    if type(def) ~= "table" then error("bot.doctrine: pass a table", 2) end
    local base = def.base ~= false and (bot.doctrines[def.base or "balanced"]) or nil
    if def.base and def.base ~= false and not base then
        error("bot.doctrine: unknown base '" .. tostring(def.base) .. "'", 2)
    end
    local out = {}
    if base then for k, v in pairs(base) do out[k] = v end end
    for k, v in pairs(def) do if k ~= "base" then out[k] = v end end
    out.name = name
    bot.doctrines[name] = out
    return out
end

local function grow(base, perMinute, cap)
    return function(t) return math.min(cap, base + perMinute * (t / 60)) end
end

-- Сбалансированная: пехота и стрелки, немного кавалерии и артиллерии; нападает волнами.
bot.doctrine("balanced", {
    base = false, description = "Balanced: infantry, shooters, some cavalry and guns; attacks in waves",
    aggression = 0.55, attackRatio = 1.25, retreatRatio = 0.6, retreatHold = 20,
    waveMin = 14, waveGrowth = 4, noAttackBefore = 240, squadSize = 14, minSquad = 5,
    workers = grow(12, 1.2, 34), armyTarget = grow(10, 5, 140),
    composition = { melee = 3, ranged = 4, cavalry = 1.5, artillery = 1 },
    batch = 3, maxQueue = 2, productionPerThink = 3, homeRadius = 90, rallyDist = 45, retarget = 25, targetPick = "nearest",
    build = {
        { building = "hou", count = 1 },
        { building = "bar", count = 1 },
        { building = "hou", count = 2, when = function(b, t) return t > 120 end },
        { building = "sta", count = 1, when = function(b, t) return t > 180 end },
        { building = "bar", count = 2, when = function(b, t) return t > 300 end },
        { building = "art", count = 1, when = function(b, t) return t > 420 end },
    },
})

-- Рашер: рано и много, пехота и кавалерия, мало рабочих; давит, пока враг не окреп.
bot.doctrine("rusher", {
    description = "Rusher: early pressure with infantry and cavalry, few workers",
    aggression = 0.85, attackRatio = 0.95, retreatRatio = 0.45, noAttackBefore = 100,
    waveMin = 8, waveGrowth = 3, squadSize = 10, minSquad = 3,
    workers = grow(8, 0.5, 18), armyTarget = grow(14, 6, 120),
    composition = { melee = 4, ranged = 2, cavalry = 3, artillery = 0.2 },
    batch = 4, rallyDist = 70,
    build = {
        { building = "bar", count = 1 },
        { building = "hou", count = 1 },
        { building = "sta", count = 1, when = function(b, t) return t > 90 end },
        { building = "bar", count = 2, when = function(b, t) return t > 150 end },
    },
})

-- Черепаха: оборона, стрелки и пушки; нападает поздно и только с большим перевесом.
bot.doctrine("turtle", {
    description = "Turtle: defence, shooters and guns; attacks late with a big advantage",
    aggression = 0.15, attackRatio = 2.0, retreatRatio = 0.8, noAttackBefore = 540, retreatHold = 40,
    waveMin = 30, waveGrowth = 6, squadSize = 16, minSquad = 8,
    workers = grow(14, 1.4, 38), armyTarget = grow(10, 4.5, 150),
    composition = { melee = 2, ranged = 5, cavalry = 0.5, artillery = 2.5 },
    batch = 3, homeRadius = 120, rallyDist = 25,
    build = {
        { building = "hou", count = 2 },
        { building = "bar", count = 1 },
        { building = "art", count = 1, when = function(b, t) return t > 240 end },
        { building = "bar", count = 2, when = function(b, t) return t > 300 end },
        { building = "tem", count = 1, when = function(b, t) return t > 420 end },
    },
})

-- Бумер: экономика вперёд, потом огромная армия одним кулаком.
bot.doctrine("boomer", {
    description = "Boomer: economy first, then one huge army",
    aggression = 0.4, attackRatio = 1.4, retreatRatio = 0.55, noAttackBefore = 480,
    waveMin = 40, waveGrowth = 8, squadSize = 18, minSquad = 10,
    workers = grow(16, 2.2, 48), armyTarget = grow(6, 6.5, 190),
    composition = { melee = 3, ranged = 4, cavalry = 2, artillery = 2 },
    batch = 5, maxQueue = 3,
    build = {
        { building = "hou", count = 2 },
        { building = "bar", count = 1, when = function(b, t) return t > 150 end },
        { building = "hou", count = 3, when = function(b, t) return t > 200 end },
        { building = "bar", count = 2, when = function(b, t) return t > 320 end },
        { building = "sta", count = 1, when = function(b, t) return t > 360 end },
        { building = "art", count = 1, when = function(b, t) return t > 420 end },
        { building = "bar", count = 3, when = function(b, t) return t > 520 end },
    },
})
