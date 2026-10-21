-- locale_test — тесты api/86_locale.lua.
--
-- Запуск целиком — python tools/run_tests.py (run.lua зовёт run_locale). Отдельно:
--   .\tools\api_test\lua.exe -e "dofile('tools/api_test/fake_game.lua'); dofile('api/10_profile.lua'); dofile('api/86_locale.lua'); dofile('tools/api_test/locale_test.lua'); local p,f=run_locale(); print(p,f); assert(f==0)"
--
-- Файлов мода здесь нет: mod.read в Lua пока не существует, поэтому источник — подставной «мод» с read/files
-- в памяти. Содержимое JSON проверяется как данные: код внутри строк не исполняется.

function run_locale(root)
    -- Из run.lua модуль грузится здесь (как у core_api_test): свой файл, свой счёт.
    if root then
        local chunk, err = loadfile(root .. "/api/86_locale.lua", "t", _ENV)
        assert(chunk, err)
        chunk()
    end
    local passed, failed = 0, 0
    local function check(title, got, want)
        if got == want then passed = passed + 1 else
            failed = failed + 1
            print(("FAIL %s: got %s, want %s"):format(title, tostring(got), tostring(want)))
        end
    end
    local function checkTrue(title, v) check(title, v and true or false, true) end
    local function checkFalse(title, v) check(title, v and true or false, false) end
    local function contains(title, text, frag)
        local ok = type(text) == "string" and text:find(frag, 1, true) ~= nil
        if ok then passed = passed + 1 else
            failed = failed + 1
            print(("FAIL %s: %q does not contain %q"):format(title, tostring(text), frag))
        end
    end
    local function checkErr(title, fn, frag)
        local ok, err = pcall(fn)
        if ok then
            failed = failed + 1
            print(("FAIL %s: no error"):format(title))
        else
            contains(title, tostring(err), frag)
        end
    end

    -- Чистое состояние: прошлые прогоны (и другие стенды) не должны влиять.
    for _, id in ipairs(locale.list()) do locale.unload(id) end
    locale.clearWarnings()
    locale.use(nil)
    locale.setLanguage(nil)
    locale.setFallback("en")

    -- ── разбор JSON ──────────────────────────────────────────────────────
    local tree = locale.parseJson('{"a": {"b": "x"}, "n": 5, "t": true, "l": [1, 2]}', "t.json")
    check("json: вложенность", tree.a.b, "x")
    check("json: число", tree.n, 5)
    check("json: true", tree.t, true)
    check("json: массив", tree.l[2], 2)
    check("json: кириллица как есть", (locale.parseJson('{"k":"Авіаудар"}')).k, "Авіаудар")
    check("json: \\u кириллица", (locale.parseJson('{"k":"\\u0410\\u0432"}')).k, "Ав")
    check("json: суррогатная пара", (locale.parseJson('{"k":"\\ud83d\\ude00"}')).k, "\240\159\152\128")
    check("json: escapes", (locale.parseJson('{"k":"a\\n\\t\\"b\\\\"}')).k, 'a\n\t"b\\')
    check("json: BOM снимается", (locale.parseJson('\239\187\191{"k":"v"}')).k, "v")
    check("json: пустой объект", next((locale.parseJson("{}"))), nil)

    local function perr(text) local v, e = locale.parseJson(text, "f.json") return v, e end
    local v, e = perr('{"a": 1,}')
    check("json: хвостовая запятая — ошибка", v, nil)
    contains("json: позиция ошибки строка:столбец", e, "f.json:1:9:")
    v, e = perr('{\n  "a": 1,\n  "b": }\n')
    contains("json: ошибка на третьей строке", e, "f.json:3:8:")
    v, e = perr('{"a": "x')
    contains("json: строка не закрыта", e, "unterminated string")
    v, e = perr('{"a": 1} x')
    contains("json: мусор после значения", e, "unexpected data after")
    v, e = perr('{"a": 01}')
    contains("json: ведущий ноль", e, "leading zero")
    v, e = perr('{"a": "\\ud800"}')
    contains("json: одинокий суррогат", e, "surrogate")
    v, e = perr('{"a": "x\ty"}')
    contains("json: управляющий символ в строке", e, "control character")
    v, e = perr('{"a": "\255\254"}')
    contains("json: битый UTF-8", e, "invalid UTF-8")
    v, e = perr('// комментарий\n{}')
    contains("json: комментарии не допускаются", e, "unexpected '/'")
    v, e = perr('null')
    contains("json: верхний уровень null", e, "top level")
    v, e = perr(string.rep("[", 40) .. string.rep("]", 40))
    contains("json: слишком глубокая вложенность", e, "nesting deeper")
    v, e = perr(string.rep(" ", 1024 * 1024 + 1))
    contains("json: слишком большой файл", e, "larger than")
    v, e = locale.parseJson(nil, "f.json")
    contains("json: не строка", e, "text expected")
    -- Кириллица в позиции: столбец считается в символах, а не байтах.
    v, e = perr('{"ключ": 1,}')
    contains("json: столбец в символах UTF-8", e, "f.json:1:12:")

    -- JSON — данные, а не код: ничего не исполняется.
    local evil = locale.parseJson('{"k":"os.exit(1) --[[ ]] ; error(\\"boom\\")"}')
    check("json: код внутри строки остаётся строкой", evil.k, 'os.exit(1) --[[ ]] ; error("boom")')

    -- ── загрузка, вложенные ключи, подстановка ──────────────────────────
    local UK = [[{
  "UI": { "ATTACK": { "TITLE": "Авіаудар", "DAMAGE": "Завдає {damage} шкоди" } },
  "PLAIN": "Звичайний текст",
  "ESC": "Дужки {{так}} і {name}",
  "UNITS": { "one": "{count} вояк", "few": "{count} вояки", "many": "{count} вояків", "other": "{count} вояка" }
}]]
    local EN = [[{
  "UI": { "ATTACK": { "TITLE": "Airstrike", "DAMAGE": "Deals {damage} damage", "ONLYEN": "English only" } },
  "UNITS": { "one": "{count} soldier", "other": "{count} soldiers" }
}]]
    local ok, count = locale.loadText("my_mod", "uk", UK)
    checkTrue("loadText: uk", ok)
    check("loadText: число ключей", count, 5)
    checkTrue("loadText: en", (locale.loadText("my_mod", "en", EN)))
    check("list: языки по алфавиту", table.concat(locale.list("my_mod"), ","), "en,uk")
    check("list: моды", table.concat(locale.list(), ","), "my_mod")

    locale.setLanguage("uk")
    check("language: переопределён", locale.language(), "uk")
    check("get: вложенный ключ", locale.get("UI.ATTACK.TITLE"), "Авіаудар")
    check("get: полный ключ с namespace", locale.get("my_mod.UI.ATTACK.TITLE"), "Авіаудар")
    check("get: подстановка", locale.get("UI.ATTACK.DAMAGE", { damage = 500 }), "Завдає 500 шкоди")
    check("get: дробное целое без .0", locale.get("UI.ATTACK.DAMAGE", { damage = 500.0 }), "Завдає 500 шкоди")
    check("get: дробное", locale.get("UI.ATTACK.DAMAGE", { damage = 1.5 }), "Завдає 1.5 шкоди")
    check("get: нет параметра — {name} остаётся", locale.get("UI.ATTACK.DAMAGE", {}), "Завдає {damage} шкоди")
    check("get: без params", locale.get("UI.ATTACK.DAMAGE"), "Завдає {damage} шкоди")
    check("get: экранированные скобки", locale.get("ESC", { name = "Іван" }), "Дужки {так} і Іван")
    check("get: подставленное не разбирается повторно",
        locale.get("UI.ATTACK.DAMAGE", { damage = "{damage}" }), "Завдає {damage} шкоди")
    check("get: % в значении безопасен", locale.get("UI.ATTACK.DAMAGE", { damage = "100%s%1" }), "Завдає 100%s%1 шкоди")
    check("get: вложенный параметр", locale.format("{a.b}!", { a = { b = "ok" } }), "ok!")
    check("get: таблица в параметре не подставляется", locale.format("{a}", { a = {} }), "{a}")
    check("format: непарная скобка", locale.format("a { b", {}), "a { b")
    check("format: одиночная }", locale.format("a } b", {}), "a } b")
    check("escape", locale.format(locale.escape("{x} и }"), { x = 1 }), "{x} и }")

    -- fallback: текущий -> fallback -> default -> ключ
    check("fallback: ключа нет в uk — берём en", locale.get("UI.ATTACK.ONLYEN"), "English only")
    check("fallback: нет нигде — ключ", locale.get("NO.SUCH.KEY"), "NO.SUCH.KEY")
    check("fallback: default вместо ключа", locale.get("NO.SUCH.KEY", nil, "по умолчанию"), "по умолчанию")
    checkTrue("has: есть в uk", locale.has("UI.ATTACK.TITLE"))
    checkTrue("has: есть только в fallback", locale.has("UI.ATTACK.ONLYEN"))
    checkFalse("has: нет", locale.has("NO.SUCH.KEY"))
    checkFalse("has: не строка", locale.has(42))
    check("get: не строка — tostring", locale.get(42), "42")
    locale.setLanguage("de")
    check("fallback: язык без файла — en", locale.get("UI.ATTACK.TITLE"), "Airstrike")
    locale.setFallback({ "uk", "en" })
    check("fallback: список по порядку", locale.get("UI.ATTACK.TITLE"), "Авіаудар")
    check("fallback: копия списка", table.concat(locale.fallback(), ","), "uk,en")
    locale.setFallback("en")
    checkErr("setFallback: не код", function() locale.setFallback(5) end, "language code expected")
    checkErr("setLanguage: не код", function() locale.setLanguage(5) end, "language code expected")

    -- регион: pt-br -> pt
    locale.loadText("my_mod", "pt", '{"HELLO":"Olá"}')
    locale.setLanguage("pt-BR")
    check("язык с регионом -> базовый", locale.get("HELLO"), "Olá")
    locale.setLanguage("uk")

    -- язык игры: gProfile.lang
    locale.setLanguage(nil)
    FAKE.gProfile.lang = "ru"
    check("язык из игры: ru", locale.language(), "ru")
    FAKE.gProfile.lang = "Ukrainian"
    check("язык из игры: Ukrainian -> uk", locale.language(), "uk")
    FAKE.gProfile.lang = "ru-RU"
    check("язык из игры: ru-RU", locale.language(), "ru-ru")
    FAKE.gProfile.lang = ""
    check("язык из игры: пусто -> en", locale.language(), "en")
    FAKE.gProfile.lang = "ru"
    check("normalize: ua -> uk", locale.normalize("ua"), "uk")
    check("normalize: English -> en", locale.normalize(" English "), "en")
    check("normalize: ru_RU", locale.normalize("ru_RU"), "ru-ru")
    check("normalize: не строка", locale.normalize(5), nil)
    locale.setLanguage("uk")

    -- plural
    check("plural uk: 1", locale.get("UNITS", { count = 1 }), "1 вояк")
    check("plural uk: 3", locale.get("UNITS", { count = 3 }), "3 вояки")
    check("plural uk: 5", locale.get("UNITS", { count = 5 }), "5 вояків")
    check("plural uk: 11", locale.get("UNITS", { count = 11 }), "11 вояків")
    check("plural uk: 21", locale.get("UNITS", { count = 21 }), "21 вояк")
    check("plural uk: 22", locale.get("UNITS", { count = 22 }), "22 вояки")
    check("plural uk: 112", locale.get("UNITS", { count = 112 }), "112 вояків")
    check("plural uk: дробное", locale.get("UNITS", { count = 1.5 }), "1.5 вояка")
    check("plural uk: без count", locale.get("UNITS"), "{count} вояка")
    check("plural: правило en", locale.plural("en", 1), "one")
    check("plural: правило en 0", locale.plural("en", 0), "other")
    check("plural: правило pl 5", locale.plural("pl", 5), "many")
    check("plural: правило pl 22", locale.plural("pl", 22), "few")
    check("plural: правило ja", locale.plural("ja", 1), "other")
    check("plural: правило fr 0", locale.plural("fr", 0), "one")
    check("plural: отрицательное", locale.plural("ru", -2), "few")
    check("plural: не число", locale.plural("ru", "x"), "other")
    locale.setLanguage("en")
    check("plural en: 1", locale.get("UNITS", { count = 1 }), "1 soldier")
    check("plural en: 2", locale.get("UNITS", { count = 2 }), "2 soldiers")
    locale.setLanguage("uk")

    -- ── namespace: два мода не перезаписывают друг друга ─────────────────
    locale.loadText("other_mod", "uk", '{"UI":{"ATTACK":{"TITLE":"Інший заголовок"}},"ONLY_OTHER":"тільки тут"}')
    check("namespace: свой мод", locale.get("my_mod.UI.ATTACK.TITLE"), "Авіаудар")
    check("namespace: чужой мод", locale.get("other_mod.UI.ATTACK.TITLE"), "Інший заголовок")
    check("namespace: короткий — по алфавиту (my_mod < other_mod)", locale.get("UI.ATTACK.TITLE"), "Авіаудар")
    locale.use("other_mod")
    check("namespace: use() — короткий из текущего мода", locale.get("UI.ATTACK.TITLE"), "Інший заголовок")
    check("namespace: use() — в чужом моде нет, ищем дальше", locale.get("PLAIN"), "Звичайний текст")
    locale.use(nil)
    check("namespace: единственный совпавший", locale.get("ONLY_OTHER"), "тільки тут")
    local Lm = locale.bind("my_mod")
    local Lo = locale.bind("other_mod")
    check("bind: my_mod", Lm.get("UI.ATTACK.TITLE"), "Авіаудар")
    check("bind: other_mod", Lo.get("UI.ATTACK.TITLE"), "Інший заголовок")
    check("bind: не лезет в чужой мод", Lm.get("ONLY_OTHER"), "ONLY_OTHER")
    checkTrue("bind: has", Lm.has("PLAIN"))
    checkFalse("bind: has чужого", Lm.has("ONLY_OTHER"))
    check("bind: default", Lm.get("NOPE", nil, "д"), "д")
    check("bind: list", table.concat(Lm.list(), ","), "en,pt,uk")
    checkErr("bind: плохой id", function() locale.bind("my mod") end, "modId must be")
    checkErr("loadText: плохой id", function() locale.loadText("a.b", "uk", "{}") end, "modId must be")
    checkErr("loadText: плохой язык", function() locale.loadText("my_mod", 5, "{}") end, "language code expected")

    -- ── ошибки загрузки не кидают, а возвращают позицию ──────────────────
    locale.clearWarnings()
    local bad, msg = locale.loadText("bad_mod", "ru", '{\n  "a": "x",\n  "b" 1\n}', "bad_mod/locale/ru.json")
    check("loadText: битый JSON — false", bad, false)
    contains("loadText: файл и строка", msg, "bad_mod/locale/ru.json:3:7:")
    check("loadText: битый язык не появился", #locale.list("bad_mod"), 0)
    local w = locale.warnings("bad_mod")
    check("warnings: ошибка JSON записана", #w, 1)
    contains("warnings: текст", w[1].text, "bad_mod/locale/ru.json:3:7")
    bad, msg = locale.loadText("bad_mod", "ru", "[1,2]")
    check("loadText: массив на верхнем уровне", bad, false)
    contains("loadText: объясняет", msg, "top level must be a JSON object")

    -- ── дубли ключей ────────────────────────────────────────────────────
    locale.clearWarnings()
    local dupText = '{\n  "A": "1",\n  "B": "x",\n  "A": "2"\n}'
    ok = locale.loadText("dup_mod", "en", dupText, "dup_mod/locale/en.json")
    checkTrue("duplicate: файл загружен", ok)
    w = locale.warnings("dup_mod")
    check("duplicate: одно предупреждение", #w, 1)
    contains("duplicate: ключ и строка", w[1].text, "dup_mod/locale/en.json:4:3: duplicate key 'A'")
    contains("duplicate: где первый", w[1].text, "first at line 2")
    check("duplicate: побеждает последний", locale.bind("dup_mod").get("A"), "2")
    locale.loadText("dup_mod", "en", dupText, "dup_mod/locale/en.json")
    check("duplicate: повтор того же предупреждения не плодится", #locale.warnings("dup_mod"), 1)
    locale.clearWarnings()
    locale.loadText("dup2_mod", "en", '{"UI.X":"flat","UI":{"X":"nested"}}', "dup2.json")
    w = locale.warnings("dup2_mod")
    check("duplicate: плоский и вложенный ключ", #w, 1)
    contains("duplicate: назван ключ", w[1].text, "duplicate key 'UI.X'")

    -- ── loadMod из «файлов мода» ────────────────────────────────────────
    local FILES = {
        ["locale/en.json"] = '{"UI":{"HELLO":"Hello"},"ONLYEN":"only en"}',
        ["locale/ru.json"] = '{"UI":{"HELLO":"Привет"}}',
        ["locale/uk.json"] = '{"UI":{"HELLO":"Привіт"}',      -- битый
    }
    local reads = {}
    local fakeMod = {
        files = function(sub)
            local out = {}
            for path in pairs(FILES) do
                local dir, name = path:match("^(.-)/([^/]+)$")
                if dir == sub then out[#out + 1] = name end
            end
            return out
        end,
        read = function(path) reads[#reads + 1] = path return FILES[path] end,
    }
    local good, info = locale.loadMod("file_mod", { source = fakeMod })
    checkTrue("loadMod: часть языков загружена", good)
    check("loadMod: языки", table.concat(info.languages, ","), "en,ru")
    check("loadMod: ошибка битого файла отдельно", #info.errors, 1)
    contains("loadMod: ошибка с путём и строкой", info.errors[1], "file_mod/locale/uk.json:1:")
    check("loadMod: читает по алфавиту", reads[1], "locale/en.json")
    local F = locale.bind("file_mod")
    locale.setLanguage("ru")
    check("loadMod: ru", F.get("UI.HELLO"), "Привет")
    check("loadMod: fallback на en", F.get("ONLYEN"), "only en")
    local readsBefore = #reads
    F.get("UI.HELLO") F.get("UI.HELLO")
    check("кэш: get не читает файлы", #reads, readsBefore)
    -- reload: подхватывает правку файла
    FILES["locale/ru.json"] = '{"UI":{"HELLO":"Здравствуйте"}}'
    check("reload: до перечитывания старое", F.get("UI.HELLO"), "Привет")
    good = locale.reload("file_mod")
    checkTrue("reload: ok", good)
    check("reload: после — новое", F.get("UI.HELLO"), "Здравствуйте")
    FILES["locale/ru.json"] = nil
    locale.reload("file_mod")
    check("reload: файл пропал — язык ушёл", table.concat(locale.list("file_mod"), ","), "en")
    local rl, why = locale.reload("never_loaded")
    check("reload: неизвестный мод", rl, false)
    contains("reload: причина", why, "unknown mod")

    -- без источника — понятная причина (mod.read в Lua пока нет)
    local g2, why2 = locale.loadMod("nosrc_mod")
    check("loadMod без источника — false", g2, false)
    contains("loadMod без источника — подсказка про mod.read", why2, "mod.read")

    -- свои read/list и явный список языков
    local g3, i3 = locale.loadMod("rl_mod", {
        read = function(p) if p == "i18n/en.json" then return '{"K":"v"}' end end,
        list = function() return { "en.json", "readme.txt", "ru.json" } end,
        dir = "i18n",
    })
    checkTrue("loadMod: read+list", g3)
    check("loadMod: пропускает нечитаемое и не-json", table.concat(i3.languages, ","), "en")
    local g4, i4 = locale.loadMod("rl2_mod", {
        read = function(p) if p == "locale/ru.json" then return '{"K":"в"}' end end,
        languages = { "ru", "uk" },
    })
    checkTrue("loadMod: languages", g4)
    check("loadMod: languages — только найденные", table.concat(i4.languages, ","), "ru")
    local g5, i5 = locale.loadMod("tbl_mod", { strings = { ru = { A = { B = "таблица" } }, en = { A = { B = "table" } } } })
    checkTrue("loadMod: strings", g5)
    locale.setLanguage("ru")
    check("loadMod: strings — вложенность", locale.bind("tbl_mod").get("A.B"), "таблица")
    check("loadTable: возвращает число ключей", select(2, locale.loadTable("tbl_mod", "uk", { X = "1", Y = { Z = "2" } })), 2)

    -- ensure / unload
    checkTrue("ensure: уже загружен", locale.ensure("tbl_mod"))
    locale.unload("tbl_mod")
    check("unload: строки ушли", locale.get("tbl_mod.A.B"), "tbl_mod.A.B")
    check("unload: мод ушёл из списка", table.concat(locale.list("tbl_mod"), ","), "")
    checkFalse("ensure: нечего грузить", locale.ensure("tbl_mod"))
    checkTrue("ensure: грузит по opts", locale.ensure("tbl_mod", { strings = { ru = { A = "x" } } }))

    -- пользовательские переопределения через store.read
    local realStore = rawget(_ENV, "store")
    _ENV.store = { read = function(ns, name)
        if ns == "ovr_mod" and name == "locale_ru.json" then return '{"A":"пользовательский"}' end
    end }
    locale.loadMod("ovr_mod", { strings = { ru = { A = "из мода", B = "из мода B" } } })
    local O = locale.bind("ovr_mod")
    check("override: store перекрывает мод", O.get("A"), "пользовательский")
    check("override: остальное не тронуто", O.get("B"), "из мода B")
    _ENV.store = realStore

    -- JSON не из объекта: loadText / loadMod не бросают, а возвращают false и строку
    for _, bad in ipairs({ "false", "true", "null", "123", '"x"', "[1,2]", "[]" }) do
        local okCall, good, why = pcall(locale.loadText, "bad_json", "ru", bad)
        checkTrue("loadText(" .. bad .. "): не бросает", okCall)
        if bad ~= "[]" then
            checkFalse("loadText(" .. bad .. "): false", good)
            check("loadText(" .. bad .. "): причина — строка", type(why), "string")
        end
    end
    for _, w in ipairs(locale.warnings("bad_json")) do check("warnings: текст — строка", type(w.text), "string") end
    local okMod, gMod, iMod = pcall(locale.loadMod, "bad_mod", {
        read = function(p)
            if p == "locale/en.json" then return "false" end
            if p == "locale/ru.json" then return '{"K":"к"}' end
            if p == "locale/uk.json" then return '"просто строка"' end
        end })
    checkTrue("loadMod: JSON не из объекта не бросает", okMod)
    checkTrue("loadMod: остальные языки грузятся", gMod)
    check("loadMod: языки без плохих", table.concat(iMod.languages, ","), "ru")
    check("loadMod: ошибки по плохим файлам", #iMod.errors, 2)
    for _, e in ipairs(iMod.errors) do check("loadMod: ошибка — строка", type(e), "string") end
    -- пользовательский файл переопределения тоже не из объекта
    _ENV.store = { read = function(ns, name)
        if ns == "bad_ovr" and name == "locale_ru.json" then return "false" end
        if ns == "bad_ovr" and name == "locale_en.json" then return "[1]" end
    end }
    local okOvr, gOvr, iOvr = pcall(locale.loadMod, "bad_ovr", { strings = { ru = { A = "a" }, en = { A = "b" } } })
    checkTrue("override: JSON не из объекта не бросает", okOvr)
    checkTrue("override: мод всё равно загружен", gOvr)
    check("override: ошибки записаны", #iOvr.errors, 2)
    check("override: строки мода на месте", locale.bind("bad_ovr").get("A"), "a")
    _ENV.store = realStore
    -- имя языка идёт в путь файла: «..», слэши и двоеточия не читаются
    local asked = {}
    locale.loadMod("path_mod", { languages = { "../evil", "ru/../x", "C:evil", "uk" },
        read = function(p) asked[#asked + 1] = p return '{"K":"v"}' end })
    check("loadMod: только безопасные имена файлов", table.concat(asked, ","), "locale/uk.json")

    -- bundle: страница CEF получает строки до открытия
    locale.setLanguage("uk")
    locale.setFallback("en")
    local bundle = locale.bundle("my_mod", { prefix = "UI.ATTACK." })
    check("bundle: ключ с переводом", bundle["UI.ATTACK.TITLE"], "Авіаудар")
    check("bundle: ключ из fallback", bundle["UI.ATTACK.ONLYEN"], "English only")
    check("bundle: чужой префикс не попал", bundle["PLAIN"], nil)
    check("bundle: другой язык", locale.bundle("my_mod", { lang = "en" })["UI.ATTACK.TITLE"], "Airstrike")
    check("bundle: plural с params", locale.bundle("my_mod", { prefix = "UNITS", params = { count = 2 } }).UNITS, "2 вояки")
    check("bundle: нет мода — пусто", next(locale.bundle("ghost_mod")), nil)

    -- missing
    locale.clearWarnings()
    locale.get("MISSING.ONE") locale.get("MISSING.ONE") locale.get("MISSING.TWO")
    check("missing: без повторов, по алфавиту", table.concat(locale.missing(), ","), "MISSING.ONE,MISSING.TWO")

    -- UTF-8 end-to-end
    locale.setLanguage("ru")
    locale.loadText("utf_mod", "ru", '{"S":"Ёлка — 🎄 «кавычки» \\u00e9"}')
    check("utf8: целиком", locale.bind("utf_mod").get("S"), "Ёлка — 🎄 «кавычки» é")

    -- не оставляем следов для соседних стендов
    for _, id in ipairs(locale.list()) do locale.unload(id) end
    locale.clearWarnings()
    locale.setLanguage(nil)
    locale.setFallback("en")
    locale.use(nil)
    return passed, failed
end
