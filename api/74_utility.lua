-- utility — utility-ИИ: выбор действия по оценкам, а не по жёстким правилам.
--
-- Чистый Lua, работает везде. Идея: у каждого варианта (атаковать, защищаться, строить...) есть несколько
-- «соображений» — число из мира (сила армии, угроза базе, золото), пропущенное через кривую в 0..1. Оценки
-- перемножаются, побеждает лучшая. Так поведение плавно меняется вместе с миром, а не прыгает на порогах.
--
--   local options = {
--       utility.option("attack", { utility.consider(function(c) return c.armyRatio end, utility.curve.logistic(8, 1.2)),
--                                  utility.consider(function(c) return c.homeThreat end, utility.curve.inverse()) },
--                      { weight = 1.1 }),
--       utility.option("defend", { utility.consider(function(c) return c.homeThreat end, utility.curve.linear()) }),
--   }
--   local best, score, all = utility.choose(options, ctx, { current = "defend", inertia = 0.15 })
--
-- curve.*: linear(min, max), inverse(min, max), quadratic(power, min, max), logistic(steepness, midpoint),
--          step(threshold), constant(v), bell(center, width), custom(fn). Вход обрезается до [0, 1] после нормировки
--          на (min, max), поэтому подавайте «сырые» числа и диапазон — не нормируйте руками.
-- choose: inertia — прибавка к текущему варианту (чтобы не метаться); epsilon + rng — случайный выбор среди
--         вариантов, отстающих от лучшего не более чем на epsilon (для живости; rng — детерминированный из rng.new).
-- Метод «компенсации» Дейва Марка: произведение оценок по n соображениям поправляется, чтобы много соображений
-- не обнуляло вариант само по себе.

utility = {}
utility.curve = {}

local function clamp01(v)
    if v ~= v then return 0 end
    if v < 0 then return 0 elseif v > 1 then return 1 end
    return v
end

local function norm(x, lo, hi)
    lo, hi = lo or 0, hi or 1
    if hi == lo then return x >= hi and 1 or 0 end
    return clamp01((x - lo) / (hi - lo))
end

function utility.curve.linear(lo, hi) return function(x) return norm(x, lo, hi) end end
function utility.curve.inverse(lo, hi) return function(x) return 1 - norm(x, lo, hi) end end
function utility.curve.quadratic(power, lo, hi)
    power = power or 2
    return function(x) return norm(x, lo, hi) ^ power end
end
-- Логистика: плавный переход вокруг midpoint (в тех же единицах, что вход), steepness — крутизна.
function utility.curve.logistic(steepness, midpoint)
    steepness, midpoint = steepness or 10, midpoint or 0.5
    return function(x) return clamp01(1 / (1 + math.exp(-steepness * (x - midpoint)))) end
end
function utility.curve.step(threshold)
    return function(x) return x >= threshold and 1 or 0 end
end
function utility.curve.constant(v)
    return function() return clamp01(v) end
end
-- Колокол: максимум в center, ширина width.
function utility.curve.bell(center, width)
    width = width or 0.25
    return function(x) local d = (x - center) / width return clamp01(math.exp(-d * d)) end
end
function utility.curve.custom(fn)
    return function(x) return clamp01(fn(x)) end
end

-- Соображение: input(ctx) → число, curve → 0..1, weight — степень важности (1 — обычная).
function utility.consider(input, curve, weight)
    if type(input) ~= "function" then error("utility.consider: input must be a function(ctx) -> number", 2) end
    curve = curve or utility.curve.linear()
    if type(curve) ~= "function" then error("utility.consider: curve must be a function (see utility.curve.*)", 2) end
    return { input = input, curve = curve, weight = weight or 1 }
end

-- Вариант: name, список соображений, параметры { weight, bonus, cooldown, available(ctx) }.
function utility.option(name, considerations, opts)
    if type(name) ~= "string" or name == "" then error("utility.option: name must be a non-empty string", 2) end
    if type(considerations) ~= "table" then error("utility.option: pass a list of considerations", 2) end
    opts = opts or {}
    return { name = name, considerations = considerations, weight = opts.weight or 1, bonus = opts.bonus or 0,
             available = opts.available, run = opts.run }
end

-- Оценка одного варианта: возвращает score и таблицу оценок соображений (для отладки).
function utility.score(option, ctx)
    if option.available and not option.available(ctx) then return 0, {} end
    local n = #option.considerations
    if n == 0 then return option.weight + option.bonus, {} end
    local product, parts = 1, {}
    for i, c in ipairs(option.considerations) do
        local v = clamp01(c.curve(c.input(ctx)))
        if c.weight ~= 1 then v = v ^ c.weight end
        parts[i] = v
        product = product * v
        if product == 0 then break end
    end
    -- компенсация: чем больше соображений, тем сильнее поправка
    local mod = 1 - 1 / n
    local make = (1 - product) * mod
    local final = product + make * product
    return final * option.weight + option.bonus, parts
end

-- Выбор: возвращает лучший вариант, его оценку и таблицу всех оценок { [name] = score }.
function utility.choose(options, ctx, opts)
    if type(options) ~= "table" or #options == 0 then error("utility.choose: pass a non-empty list of options", 2) end
    opts = opts or {}
    local scores, best, bestScore = {}, nil, -1
    for _, o in ipairs(options) do
        local s = utility.score(o, ctx)
        if opts.current and o.name == opts.current then s = s + (opts.inertia or 0) end
        scores[o.name] = s
        if s > bestScore then best, bestScore = o, s end
    end
    if opts.epsilon and opts.rng and bestScore > 0 then
        local pool = {}
        for _, o in ipairs(options) do
            if scores[o.name] >= bestScore - opts.epsilon then pool[#pool + 1] = o end
        end
        if #pool > 1 then best = pool[opts.rng:nextInt(1, #pool)] end
        bestScore = scores[best.name]
    end
    return best, bestScore, scores
end

-- Сортированный список «имя=оценка» для лога.
function utility.explain(scores)
    local names = {}
    for name in pairs(scores) do names[#names + 1] = name end
    table.sort(names, function(a, b)
        if scores[a] ~= scores[b] then return scores[a] > scores[b] end
        return a < b
    end)
    local out = {}
    for _, name in ipairs(names) do out[#out + 1] = string.format("%s=%.2f", name, scores[name]) end
    return table.concat(out, " ")
end
