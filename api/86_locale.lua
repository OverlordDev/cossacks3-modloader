-- locale — локализация строк модов из JSON: вложенные ключи, {placeholder}, plural, fallback языка.
--
--   locale.loadMod("my_mod", { source = mod })     -- читает locale/<язык>.json мода (нужен mod.read, см. ниже)
--   locale.get("UI.ATTACK.TITLE")                  -- текущий мод (locale.use / bind) или единственный совпавший
--   locale.get("my_mod.UI.ATTACK.TITLE")           -- полный ключ с namespace мода
--   locale.get("UI.ATTACK.DAMAGE", { damage = 500 })       -- "Завдає 500 шкоди"
--   locale.get("UI.UNITS", { count = 5 })                  -- plural: { "one": "...", "few": "...", "other": "..." }
--   locale.has("UI.ATTACK.TITLE")   locale.language()   locale.setFallback("en")
--   locale.reload("my_mod")         locale.list("my_mod") --> { "en", "ru", "uk" }
--
-- JSON мода (UTF-8, кириллица; вложенность = ключ через точку):
--   { "UI": { "ATTACK": { "TITLE": "Авіаудар", "DAMAGE": "Завдає {damage} шкоди" } } }
--
-- ЗАЧЕМ СВОЙ РАЗБОР JSON. json.decode движка отдаёт только nil + текст ошибки без позиции и молча склеивает
-- повторные ключи. Здесь нужны: «файл:строка:столбец» у ошибки и предупреждение о duplicate key. Содержимое
-- JSON никогда не исполняется — это обычный разбор текста, load() не используется.
--
-- ОТКУДА БЕРУТСЯ ФАЙЛЫ. Нативный mod.read(path) (core/ModFile.cpp: внутри папки мода, до 1 МБ) есть в сборках после
-- 2026-10-08; в более старых из Lua файл мода прочесть нечем: в окружении нет io, а mod.files только перечисляет
-- имена. Нужен нативный mod.read(path) (внутри папки мода, до 1 МБ) — см. reports/locale-diplomacy-report.md.
-- Пока его нет, работают остальные пути: opts.read/opts.list (свои функции), opts.strings (готовые таблицы,
-- например из require("locale_ru")), locale.loadText(...) (JSON-строка) и пользовательские переопределения в
-- modloader/data/<мод>/locale_<язык>.json (через store.read, он в окружении есть).
--
-- Namespace: у каждого мода свои строки — «my_mod.UI.ATTACK.TITLE» и «other.UI.ATTACK.TITLE» не мешают друг другу.
-- Короткий ключ ищется сначала в текущем моде (locale.use(modId) / locale.bind(modId)), потом во всех остальных
-- по алфавиту id — результат одинаков на всех машинах.
--
-- Сторона: везде (чтение строк — ни одного вызова game.exec, мир не меняется). Ошибки get/has не кидает:
-- нет ключа — вернёт ключ (или default). Загрузка тоже не кидает: возвращает false и текст ошибки.

locale = {}

local MAX_JSON = 1024 * 1024    -- больше 1 МБ локализацию не читаем
local MAX_DEPTH = 32
local MAX_WARN = 500

local mods = {}            -- [modId] = { langs = { [lang] = { map, plural, file } }, opts = {...} }
local warnList = {}        -- { { mod, text } }
local warnSeen = {}        -- [text] = true: одно и то же предупреждение не повторяем
local missingSeen = {}     -- [ключ] = true: «нет перевода» пишем один раз
local missingCount = 0
local langOverride = nil
local fallbacks = { "en" }
local currentMod = nil

-- ───── служебное ─────────────────────────────────────────────────────────

local function sortedKeys(t)
    local out = {}
    for k in pairs(t) do out[#out + 1] = k end
    table.sort(out)
    return out
end

-- Предупреждение: в список (для тестов и devtools) и в лог мода, если он есть. Повтор текста игнорируется.
local function warn(modId, text)
    text = tostring(text)   -- не строка (ctx разбора, nil) не должна ронять загрузку
    if warnSeen[text] then return end
    warnSeen[text] = true
    if #warnList < MAX_WARN then warnList[#warnList + 1] = { mod = modId, text = text } end
    local l = rawget(_ENV, "log")
    if type(l) == "table" then
        local f = l.warn or l.info
        if type(f) == "function" then pcall(f, "locale: " .. text) end
    end
end

-- Строка:столбец (столбец в символах UTF-8) по позиции в байтах.
local function lineCol(text, pos)
    local line, last = 1, 0
    local i = 1
    while true do
        local nl = text:find("\n", i, true)
        if not nl or nl >= pos then break end
        line = line + 1
        last = nl
        i = nl + 1
    end
    local prefix = text:sub(last + 1, pos - 1)
    local cols = utf8.len(prefix) or #prefix
    return line, cols + 1
end

-- ───── разбор JSON ───────────────────────────────────────────────────────

local ESC = { ['"'] = '"', ["\\"] = "\\", ["/"] = "/", b = "\b", f = "\f", n = "\n", r = "\r", t = "\t" }

-- Строгий JSON (RFC 8259): без комментариев и хвостовых запятых. Возврат: дерево, позиции ключей, дубли.
-- Ошибка: error({ pos = байт, msg = текст }) — ловится в locale.parseJson.
local function parseValue(text, pos, depth, ctx)
    local function fail(p, msg) error({ pos = p, msg = msg }, 0) end
    local function skip(p)
        local _, e = text:find("^[ \t\r\n]*", p)
        return e + 1
    end

    local parseAny

    local function parseString(p)
        local out, i = {}, p + 1
        while true do
            local s, e = text:find('^[^"\\\0-\31]+', i)
            if s then
                out[#out + 1] = text:sub(s, e)
                i = e + 1
            end
            local c = text:sub(i, i)
            if c == '"' then
                local str = table.concat(out)
                local ok, badAt = utf8.len(str)
                if not ok then fail(p, "invalid UTF-8 in string (byte " .. tostring(badAt) .. ")") end
                return str, i + 1
            elseif c == "\\" then
                local n = text:sub(i + 1, i + 1)
                if ESC[n] then
                    out[#out + 1] = ESC[n]
                    i = i + 2
                elseif n == "u" then
                    local hex = text:match("^%x%x%x%x", i + 2)
                    if not hex then fail(i, "bad \\u escape") end
                    local cp = tonumber(hex, 16)
                    local used = 6
                    if cp >= 0xD800 and cp <= 0xDBFF then
                        local low = text:match("^\\u(%x%x%x%x)", i + 6)
                        local lo = low and tonumber(low, 16)
                        if not lo or lo < 0xDC00 or lo > 0xDFFF then fail(i, "lone high surrogate in \\u escape") end
                        cp = 0x10000 + (cp - 0xD800) * 0x400 + (lo - 0xDC00)
                        used = 12
                    elseif cp >= 0xDC00 and cp <= 0xDFFF then
                        fail(i, "lone low surrogate in \\u escape")
                    end
                    out[#out + 1] = utf8.char(cp)
                    i = i + used
                else
                    fail(i, "bad escape '\\" .. n .. "'")
                end
            elseif c == "" then
                fail(p, "unterminated string")
            else
                fail(i, "control character in string")
            end
        end
    end

    local function parseNumber(p)
        local s, e = text:find("^-?%d+", p)
        if not s then fail(p, "bad number") end
        local intPart = text:sub(s, e):gsub("^-", "")
        if #intPart > 1 and intPart:sub(1, 1) == "0" then fail(p, "leading zero in number") end
        local j = e + 1
        local fs, fe = text:find("^%.%d+", j)
        if fs then j = fe + 1 elseif text:sub(j, j) == "." then fail(j, "bad number: digit expected after '.'") end
        local es, ee = text:find("^[eE][+-]?%d+", j)
        if es then j = ee + 1 elseif text:find("^[eE]", j) then fail(j, "bad number: exponent without digits") end
        return tonumber(text:sub(p, j - 1)), j
    end

    parseAny = function(p, d)
        if d > MAX_DEPTH then fail(p, "nesting deeper than " .. MAX_DEPTH) end
        p = skip(p)
        local c = text:sub(p, p)
        if c == "{" then
            local obj, where = {}, {}
            ctx.where[obj] = where
            p = skip(p + 1)
            if text:sub(p, p) == "}" then return obj, p + 1 end
            while true do
                if text:sub(p, p) ~= '"' then fail(p, "object key (string) expected") end
                local keyPos = p
                local key
                key, p = parseString(p)
                p = skip(p)
                if text:sub(p, p) ~= ":" then fail(p, "':' expected after key") end
                local val
                val, p = parseAny(p + 1, d + 1)
                if where[key] then
                    ctx.dups[#ctx.dups + 1] = { key = key, pos = keyPos, first = where[key] }
                end
                where[key] = where[key] or keyPos
                obj[key] = val
                p = skip(p)
                local sep = text:sub(p, p)
                if sep == "," then
                    p = skip(p + 1)
                elseif sep == "}" then
                    return obj, p + 1
                else
                    fail(p, "',' or '}' expected")
                end
            end
        elseif c == "[" then
            local arr = {}
            p = skip(p + 1)
            if text:sub(p, p) == "]" then return arr, p + 1 end
            while true do
                local val
                val, p = parseAny(p, d + 1)
                if val == nil then val = {} end -- null в массиве: пустая таблица, flatten её пропускает
                arr[#arr + 1] = val
                p = skip(p)
                local sep = text:sub(p, p)
                if sep == "," then
                    p = skip(p + 1)
                elseif sep == "]" then
                    return arr, p + 1
                else
                    fail(p, "',' or ']' expected")
                end
            end
        elseif c == '"' then
            return parseString(p)
        elseif c == "-" or c:match("%d") then
            return parseNumber(p)
        elseif text:sub(p, p + 3) == "true" then
            return true, p + 4
        elseif text:sub(p, p + 4) == "false" then
            return false, p + 5
        elseif text:sub(p, p + 3) == "null" then
            return nil, p + 4
        elseif c == "" then
            fail(p, "unexpected end of file")
        else
            fail(p, "unexpected '" .. c .. "'")
        end
    end

    return parseAny(pos, depth)
end

-- locale.parseJson(text, source): разобрать JSON-текст. Парам: source — имя для сообщений ("my_mod/locale/ru.json").
-- Возврат: дерево, ctx ({ where = позиции ключей, dups = повторы }) либо nil, "source:строка:столбец: сообщение".
-- Сторона: везде. Не кидает.
function locale.parseJson(text, source)
    source = tostring(source or "json")
    if type(text) ~= "string" then return nil, source .. ": text expected" end
    if #text > MAX_JSON then return nil, source .. ": file is larger than " .. MAX_JSON .. " bytes" end
    if text:sub(1, 3) == "\239\187\191" then text = "   " .. text:sub(4) end -- BOM: позиции не съезжают
    local ctx = { where = setmetatable({}, { __mode = "k" }), dups = {}, text = text }
    local ok, val, nextPos = pcall(parseValue, text, 1, 1, ctx)
    if not ok then
        local e = val
        if type(e) == "table" and e.pos then
            local line, col = lineCol(text, e.pos)
            return nil, ("%s:%d:%d: %s"):format(source, line, col, e.msg)
        end
        return nil, source .. ": " .. tostring(e)
    end
    if val == nil then return nil, source .. ":1:1: top level must be a JSON object, got null" end
    local tail = text:find("[^ \t\r\n]", nextPos)
    if tail then
        local line, col = lineCol(text, tail)
        return nil, ("%s:%d:%d: unexpected data after the JSON value"):format(source, line, col)
    end
    return val, ctx
end

-- ───── язык ──────────────────────────────────────────────────────────────

local ALIASES = {
    english = "en", russian = "ru", ukrainian = "uk", ua = "uk", german = "de", deutsch = "de", polish = "pl",
    french = "fr", spanish = "es", italian = "it", czech = "cs", portuguese = "pt", turkish = "tr",
    chinese = "zh", japanese = "ja", korean = "ko", dutch = "nl", swedish = "sv", hungarian = "hu",
    romanian = "ro", bulgarian = "bg", greek = "el", finnish = "fi", belarusian = "be",
}

-- locale.normalize(name): привести имя языка игры/файла к коду. "Russian" -> "ru", "ru-RU" -> "ru-ru", "ua" -> "uk".
-- Возврат: строка в нижнем регистре или nil, если пусто. Сторона: везде.
function locale.normalize(name)
    if type(name) ~= "string" then return nil end
    name = name:lower():gsub("[%s_]+", "-"):gsub("^%-+", ""):gsub("%-+$", "")
    if name == "" then return nil end
    if ALIASES[name] then return ALIASES[name] end
    local base, rest = name:match("^(%a+)%-(.+)$")
    if base then
        base = ALIASES[base] or base
        return base .. "-" .. rest
    end
    return name
end

local function baseOf(lang)
    return lang:match("^(%a+)%-") or lang
end

-- Язык игры: gProfile.lang через profile.get (в игре строка; точные значения в игре не проверены — поэтому
-- normalize знает и "russian", и "ru"). Нет профиля — "en".
local function gameLanguage()
    local p = rawget(_ENV, "profile")
    if type(p) == "table" and type(p.get) == "function" then
        local ok, v = pcall(p.get, "lang")
        if ok then
            local n = locale.normalize(v)
            if n then return n end
        end
    end
    return "en"
end

-- locale.language(): текущий язык. Возврат: код ("ru", "uk", "en"...). Сторона: везде.
function locale.language()
    return langOverride or gameLanguage()
end

-- locale.setLanguage(lang): принудительно задать язык (nil — снова брать из игры). Сторона: везде.
function locale.setLanguage(lang)
    if lang ~= nil and not locale.normalize(lang) then error("locale.setLanguage: language code expected", 2) end
    langOverride = lang ~= nil and locale.normalize(lang) or nil
end

-- locale.setFallback(lang или список): язык(и) на случай, когда в текущем нет ключа. По умолчанию "en".
-- Цепочка: текущий язык -> его базовый ("pt-br" -> "pt") -> fallback в заданном порядке -> сам ключ.
function locale.setFallback(lang)
    local list = type(lang) == "table" and lang or { lang }
    local out = {}
    for _, v in ipairs(list) do
        local n = locale.normalize(v)
        if not n then error("locale.setFallback: language code expected", 2) end
        out[#out + 1] = n
    end
    fallbacks = out
end

-- locale.fallback(): копия списка fallback-языков.
function locale.fallback()
    return { table.unpack(fallbacks) }
end

local function chain()
    local out, seen = {}, {}
    local function add(l)
        if l and not seen[l] then
            seen[l] = true
            out[#out + 1] = l
        end
    end
    local cur = locale.language()
    add(cur)
    add(baseOf(cur))
    for _, f in ipairs(fallbacks) do
        add(f)
        add(baseOf(f))
    end
    return out
end

-- ───── plural ────────────────────────────────────────────────────────────

local PLURAL_KEYS = { zero = true, one = true, two = true, few = true, many = true, other = true }

-- locale.plural(lang, n): категория числа в языке: "one" | "few" | "many" | "other" (по правилам CLDR для
-- основных языков). Дробные числа — "other". Сторона: везде.
function locale.plural(lang, n)
    lang = baseOf(locale.normalize(lang) or "en")
    n = tonumber(n)
    if not n or n ~= n then return "other" end
    n = math.abs(n)
    local isInt = n == math.floor(n)
    local m10, m100 = n % 10, n % 100
    if lang == "ru" or lang == "uk" or lang == "be" then
        if not isInt then return "other" end
        if m10 == 1 and m100 ~= 11 then return "one" end
        if m10 >= 2 and m10 <= 4 and (m100 < 12 or m100 > 14) then return "few" end
        return "many"
    elseif lang == "pl" then
        if n == 1 then return "one" end
        if not isInt then return "other" end
        if m10 >= 2 and m10 <= 4 and (m100 < 12 or m100 > 14) then return "few" end
        return "many"
    elseif lang == "cs" or lang == "sk" then
        if n == 1 then return "one" end
        if isInt and n >= 2 and n <= 4 then return "few" end
        return "other"
    elseif lang == "fr" or lang == "pt" then
        if n >= 0 and n < 2 then return "one" end
        return "other"
    elseif lang == "zh" or lang == "ja" or lang == "ko" or lang == "vi" or lang == "th" or lang == "id" then
        return "other"
    end
    return n == 1 and "one" or "other"
end

-- Объект вида { "one": "...", "other": "..." } — plural-значение, а не вложенный раздел.
local function isPluralObject(v)
    if type(v) ~= "table" then return false end
    local n = 0
    for k, x in pairs(v) do
        if not PLURAL_KEYS[k] or type(x) ~= "string" then return false end
        n = n + 1
    end
    return n > 0 and v.other ~= nil
end

local function pickPlural(forms, lang, count)
    local cat = locale.plural(lang, count)
    if forms[cat] then return forms[cat] end
    if forms.other then return forms.other end
    for _, k in ipairs(sortedKeys(forms)) do return forms[k] end
end

-- ───── подстановка {name} ────────────────────────────────────────────────

local function valueToText(v)
    if math.type(v) == "float" and v == math.floor(v) and math.abs(v) < 2 ^ 53 then
        return string.format("%d", v)
    end
    return tostring(v)
end

local function lookupParam(params, name)
    local cur = params
    for part in name:gmatch("[^%.]+") do
        if type(cur) ~= "table" then return nil end
        cur = cur[part]
        if cur == nil then return nil end
    end
    return cur
end

-- locale.format(template, params): подставить {name} из params (вложенное — {a.b}). «{{» и «}}» — буквальные
-- скобки. Нет параметра — {name} остаётся как есть (видно, чего не хватило). Подставленное значение повторно
-- не разбирается: «{x}» внутри значения не раскроется. Возврат: строка. Сторона: везде. Не кидает.
function locale.format(template, params)
    template = tostring(template)
    if type(params) ~= "table" then params = {} end
    local out, i, n = {}, 1, #template
    while i <= n do
        local c = template:sub(i, i)
        if c == "{" then
            if template:sub(i + 1, i + 1) == "{" then
                out[#out + 1] = "{"
                i = i + 2
            else
                local j = template:find("}", i + 1, true)
                local name = j and template:sub(i + 1, j - 1)
                if name and name:match("^[%w_%.]+$") then
                    local v = lookupParam(params, name)
                    if v == nil or type(v) == "table" or type(v) == "function" then
                        out[#out + 1] = "{" .. name .. "}"
                    else
                        out[#out + 1] = valueToText(v)
                    end
                    i = j + 1
                else
                    out[#out + 1] = "{"
                    i = i + 1
                end
            end
        elseif c == "}" then
            out[#out + 1] = "}"
            i = i + (template:sub(i + 1, i + 1) == "}" and 2 or 1)
        else
            local j = template:find("[{}]", i) or (n + 1)
            out[#out + 1] = template:sub(i, j - 1)
            i = j
        end
    end
    return table.concat(out)
end

-- locale.escape(text): экранировать скобки в тексте игрока/чужом, чтобы format не принял его за {placeholder}.
function locale.escape(text)
    return (tostring(text):gsub("[{}]", function(c) return c .. c end))
end

-- ───── загрузка ──────────────────────────────────────────────────────────

-- Дерево -> плоская карта "A.B.C" = строка. Повторы (в т.ч. «UI.ATTACK» и вложенный UI/ATTACK) — предупреждения.
local function flatten(modId, file, tree, ctx, text)
    local map, plural = {}, {}
    local function dupWarn(key, pos, first)
        local line, col = lineCol(text, pos)
        local msg = ("%s:%d:%d: duplicate key '%s'"):format(file, line, col, key)
        if first then msg = msg .. (" (first at line %d)"):format((lineCol(text, first))) end
        warn(modId, msg .. "; the last value wins")
    end
    for _, d in ipairs(ctx.dups) do dupWarn(d.key, d.pos, d.first) end

    local function put(key, value, pos)
        if map[key] ~= nil then dupWarn(key, pos or 1, nil) end
        map[key] = value
    end
    local function walk(node, prefix, depth)
        if type(node) == "string" then
            put(prefix, node)
        elseif type(node) == "number" or type(node) == "boolean" then
            put(prefix, tostring(node))
        elseif type(node) == "table" then
            if next(node) ~= nil and #node == 0 and isPluralObject(node) then
                local forms = {}
                for k, v in pairs(node) do forms[k] = v end
                put(prefix, forms)
                plural[prefix] = true
                return
            end
            local where = ctx.where[node]
            if #node > 0 or next(node) == nil then
                for i, v in ipairs(node) do
                    if v ~= false or type(v) == "boolean" then walk(v, prefix .. "." .. i, depth + 1) end
                end
            else
                for _, k in ipairs(sortedKeys(node)) do
                    local key = prefix == "" and k or (prefix .. "." .. k)
                    if type(node[k]) == "string" then
                        if map[key] ~= nil then dupWarn(key, where and where[k] or 1, nil) end
                        map[key] = node[k]
                    else
                        walk(node[k], key, depth + 1)
                    end
                end
            end
        end
    end
    walk(tree, "", 0)
    return map, plural
end

local function entry(modId)
    local m = mods[modId]
    if not m then
        m = { langs = {}, opts = nil }
        mods[modId] = m
    end
    return m
end

local function checkMod(modId, where)
    if type(modId) ~= "string" or not modId:match("^[%w_]+$") then
        error("locale." .. where .. ": modId must be a string of letters, digits and '_'", 3)
    end
end

-- locale.loadText(modId, lang, jsonText [, fileName]): добавить язык из JSON-строки. Замещает прежний язык мода.
-- Возврат: true, число ключей — либо false, "файл:строка:столбец: ошибка". Сторона: везде. Ошибки аргументов кидает.
function locale.loadText(modId, lang, jsonText, fileName)
    checkMod(modId, "loadText")
    local code = locale.normalize(lang)
    if not code then error("locale.loadText: language code expected", 2) end
    local file = fileName or (modId .. "/locale/" .. code .. ".json")
    local tree, ctx = locale.parseJson(jsonText, file)
    if tree == nil then   -- ошибка разбора: ctx — текст ошибки (false/0/"x" — уже значения, их разбирает проверка ниже)
        warn(modId, ctx)
        return false, tostring(ctx)
    end
    if type(tree) ~= "table" or (#tree > 0) then
        local msg = file .. ":1:1: top level must be a JSON object"
        warn(modId, msg)
        return false, msg
    end
    local map, plural = flatten(modId, file, tree, ctx, ctx.text)
    entry(modId).langs[code] = { map = map, plural = plural, file = file }
    local count = 0
    for _ in pairs(map) do count = count + 1 end
    return true, count
end

-- locale.loadTable(modId, lang, tbl): добавить язык из готовой Lua-таблицы (как JSON-дерево: вложенность = точка).
-- Для require("locale_ru") и тестов. Возврат: true, число ключей. Таблица не изменяется.
function locale.loadTable(modId, lang, tbl)
    checkMod(modId, "loadTable")
    local code = locale.normalize(lang)
    if not code then error("locale.loadTable: language code expected", 2) end
    if type(tbl) ~= "table" then error("locale.loadTable: table expected", 2) end
    local file = modId .. "/locale/" .. code .. " (table)"
    local ctx = { where = {}, dups = {}, text = "" }
    local map, plural = flatten(modId, file, tbl, ctx, "")
    entry(modId).langs[code] = { map = map, plural = plural, file = file }
    local count = 0
    for _ in pairs(map) do count = count + 1 end
    return true, count
end

local DEFAULT_CODES = { "en", "ru", "uk", "ua", "de", "pl", "fr", "es", "it", "cs", "pt", "tr", "zh", "ja", "ko" }

local function readSources(modId, opts)
    local dir = opts.dir or "locale"
    local reader = opts.read
    local lister = opts.list
    local src = opts.source
    if type(src) == "table" then
        if not reader and type(src.read) == "function" then
            reader = function(rel) return src.read(rel) end
        end
        if not lister and type(src.files) == "function" then
            lister = function() return src.files(dir) end
        end
    end
    return dir, reader, lister
end

-- locale.loadMod(modId [, opts]): прочитать все языки мода и запомнить, откуда, для reload.
-- opts: source = таблица mod (с files/read); read = function(относительный путь) -> текст; list = function() -> имена
--   файлов; dir = "locale"; languages = { "ru", "uk" } (если список файлов получить нечем); strings = { ru = таблица }.
-- Возврат: true, { languages = {...}, errors = {...} } либо false, "причина" (если не нашлось ни одного языка).
-- Сторона: везде. Вызывать ДО открытия страницы CEF (иначе страница получит ключи вместо текста).
function locale.loadMod(modId, opts)
    checkMod(modId, "loadMod")
    opts = opts or {}
    local m = entry(modId)
    m.opts = opts
    m.langs = {}
    local errors, loaded = {}, {}
    local dir, reader, lister = readSources(modId, opts)

    local function record(ok, err, code)
        if ok then loaded[#loaded + 1] = code else errors[#errors + 1] = err end
    end

    if type(opts.strings) == "table" then
        for _, code in ipairs(sortedKeys(opts.strings)) do
            local ok, err = pcall(locale.loadTable, modId, code, opts.strings[code])
            record(ok, err, locale.normalize(code))
        end
    end

    if reader then
        local names = {}
        if type(opts.languages) == "table" then
            for _, l in ipairs(opts.languages) do names[#names + 1] = tostring(l) end
        elseif lister then
            local ok, list = pcall(lister)
            if ok and type(list) == "table" then
                for _, f in ipairs(list) do
                    local base = tostring(f):match("^(.+)%.json$")
                    if base then names[#names + 1] = base end
                end
            end
        else
            for _, c in ipairs(DEFAULT_CODES) do names[#names + 1] = c end   -- копия: общую константу не сортируем
        end
        table.sort(names)
        for _, name in ipairs(names) do
            local code = locale.normalize(name)
            -- имя файла идёт в путь: только буквы, цифры, _ и -, никаких «..», «/», «:»
            if code and name:match("^%a[%w_%-]*$") then
                local ok, text = pcall(reader, dir .. "/" .. name .. ".json")
                if ok and type(text) == "string" then
                    local called, good, err = pcall(locale.loadText, modId, code, text,
                        modId .. "/" .. dir .. "/" .. name .. ".json")
                    if called then record(good, err, code) else record(false, tostring(good), code) end
                end
            end
        end
    end

    -- Пользовательские переопределения: modloader/data/<мод>/locale_<язык>.json поверх строк мода.
    local st = rawget(_ENV, "store")
    if type(st) == "table" and type(st.read) == "function" then
        local langsToTry = {}
        for _, l in ipairs(loaded) do langsToTry[#langsToTry + 1] = l end
        for _, code in ipairs(langsToTry) do
            local ok, text = pcall(st.read, modId, "locale_" .. code .. ".json")
            if ok and type(text) == "string" then
                local tree, ctx = locale.parseJson(text, "data/" .. modId .. "/locale_" .. code .. ".json")
                if type(tree) == "table" and #tree == 0 then
                    local over = flatten(modId, "override", tree, ctx, ctx.text)
                    for k, v in pairs(over) do m.langs[code].map[k] = v end
                else
                    local msg = tree == nil and tostring(ctx)
                        or ("data/" .. modId .. "/locale_" .. code .. ".json:1:1: top level must be a JSON object")
                    errors[#errors + 1] = msg
                    warn(modId, msg)
                end
            end
        end
    end

    table.sort(loaded)
    if #loaded == 0 and #errors == 0 then
        local msg = "no language files found for mod '" .. modId .. "'"
        if not reader and not opts.strings then
            msg = msg .. " (pass source/read/strings: reading mod files from Lua needs native mod.read)"
        end
        return false, msg
    end
    currentMod = currentMod or modId
    return #loaded > 0, { languages = loaded, errors = errors }
end

-- locale.reload(modId): перечитать мод из тех же источников (после правки JSON). Возврат: как у loadMod.
-- Мод не загружался — false, "unknown mod". Сторона: везде.
function locale.reload(modId)
    checkMod(modId, "reload")
    local m = mods[modId]
    if not m or not m.opts then return false, "unknown mod '" .. modId .. "'" end
    warnSeen = {}
    return locale.loadMod(modId, m.opts)
end

-- locale.ensure(modId, opts): загрузить мод, если ещё не загружен. Возврат: true, если строки есть.
function locale.ensure(modId, opts)
    checkMod(modId, "ensure")
    local m = mods[modId]
    if m and next(m.langs) then return true end
    return (locale.loadMod(modId, opts)) and true or false
end

-- locale.unload(modId): забыть строки мода (выгрузка мода, .reload). Сторона: везде.
function locale.unload(modId)
    checkMod(modId, "unload")
    mods[modId] = nil
    if currentMod == modId then currentMod = nil end
end

-- locale.list(modId): языки, загруженные для мода, по алфавиту. Без аргумента — id загруженных модов.
function locale.list(modId)
    if modId == nil then return sortedKeys(mods) end
    local m = mods[modId]
    return m and sortedKeys(m.langs) or {}
end

-- locale.use(modId): мод по умолчанию для коротких ключей. Сторона: везде.
function locale.use(modId)
    if modId ~= nil then checkMod(modId, "use") end
    currentMod = modId
end

-- locale.warnings([modId]): список предупреждений { mod, text } (дубли ключей, битый JSON, ...).
function locale.warnings(modId)
    local out = {}
    for _, w in ipairs(warnList) do
        if modId == nil or w.mod == modId then out[#out + 1] = { mod = w.mod, text = w.text } end
    end
    return out
end

-- locale.clearWarnings(): сбросить список предупреждений и «нет перевода».
function locale.clearWarnings()
    warnList, warnSeen, missingSeen, missingCount = {}, {}, {}, 0
end

-- ───── поиск строки ──────────────────────────────────────────────────────

local function findIn(modId, key, langs)
    local m = mods[modId]
    if not m then return nil end
    for _, lang in ipairs(langs) do
        local l = m.langs[lang]
        if l then
            local v = l.map[key]
            if v ~= nil then return v, lang end
        end
    end
end

-- Кандидаты namespace: явный «mod.ключ», текущий мод, затем все по алфавиту. Возврат: список { modId, ключ }.
local function candidates(key, forceMod)
    local out, seen = {}, {}
    local function add(modId, k)
        local sig = modId .. "\0" .. k
        if mods[modId] and not seen[sig] then
            seen[sig] = true
            out[#out + 1] = { modId, k }
        end
    end
    if forceMod then
        add(forceMod, key)
        return out
    end
    local head, rest = key:match("^([%w_]+)%.(.+)$")
    if head and mods[head] then add(head, rest) end
    if currentMod then add(currentMod, key) end
    for _, id in ipairs(sortedKeys(mods)) do add(id, key) end
    return out
end

local function resolve(key, params, forceMod)
    if type(key) ~= "string" or key == "" then return nil end
    local langs = chain()
    for _, c in ipairs(candidates(key, forceMod)) do
        local v, lang = findIn(c[1], c[2], langs)
        if v ~= nil then return v, lang end
    end
end

local function render(v, lang, params)
    if type(v) == "table" then
        local count = type(params) == "table" and params.count or nil
        v = pickPlural(v, lang, count)
    end
    if v == nil then return nil end
    if type(params) == "table" then return locale.format(v, params) end
    return locale.format(v, nil)
end

-- locale.get(key [, params [, default]]): строка по ключу в текущем языке с подстановкой {name} из params.
-- Цепочка: текущий язык -> fallback -> default -> сам key. params.count выбирает plural-форму.
-- Возврат: строка (всегда). Сторона: везде. Не кидает.
function locale.get(key, params, default)
    local v, lang = resolve(key, params)
    if v ~= nil then return render(v, lang, params) end
    if type(key) == "string" and not missingSeen[key] and missingCount < MAX_WARN then
        missingSeen[key] = true
        missingCount = missingCount + 1
    end
    if default ~= nil then return tostring(default) end
    return tostring(key)
end

-- locale.has(key): есть ли строка хоть в одном языке цепочки. Возврат: boolean. Сторона: везде.
function locale.has(key)
    return (resolve(key)) ~= nil
end

-- locale.missing(): ключи, которых не нашли (для отладки перевода), по алфавиту.
function locale.missing()
    return sortedKeys(missingSeen)
end

-- locale.bundle(modId [, opts]): все строки мода одной плоской таблицей с учётом fallback — чтобы отдать странице
-- CEF (ui.rpc / game.api) до её открытия. opts: prefix = "UI." (только эти ключи), lang = "uk", params = { count = 1 }
-- (для plural). Возврат: { ["UI.ATTACK.TITLE"] = "Авіаудар", ... }. Сторона: везде.
function locale.bundle(modId, opts)
    opts = opts or {}
    local m = mods[modId]
    local out = {}
    if not m then return out end
    local langs
    if opts.lang then
        local code = locale.normalize(opts.lang)
        langs = { code, baseOf(code) }
        for _, f in ipairs(fallbacks) do langs[#langs + 1] = f end
    else
        langs = chain()
    end
    local keys = {}
    for _, lang in ipairs(langs) do
        local l = m.langs[lang]
        if l then
            for k in pairs(l.map) do
                if not opts.prefix or k:sub(1, #opts.prefix) == opts.prefix then keys[k] = true end
            end
        end
    end
    for _, k in ipairs(sortedKeys(keys)) do
        local v, lang = findIn(modId, k, langs)
        out[k] = render(v, lang, opts.params)
    end
    return out
end

-- locale.bind(modId): объект с теми же get/has/bundle/list, привязанный к одному моду — короткие ключи
-- ищутся только в нём, глобальный locale.use не нужен. Пример: local L = locale.bind(mod.id); L.get("UI.X").
function locale.bind(modId)
    checkMod(modId, "bind")
    local b = {}
    function b.get(key, params, default)
        local v, lang = resolve(key, params, modId)
        if v ~= nil then return render(v, lang, params) end
        if default ~= nil then return tostring(default) end
        return tostring(key)
    end
    function b.has(key) return (resolve(key, nil, modId)) ~= nil end
    function b.bundle(opts) return locale.bundle(modId, opts) end
    function b.list() return locale.list(modId) end
    function b.reload() return locale.reload(modId) end
    return b
end
