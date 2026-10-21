# locale — локализация модов из JSON

Модуль `api/86_locale.lua`. Строки мода лежат в JSON по языкам, в коде — `locale.get("UI.ATTACK.TITLE")`.
Работает на любой стороне (client / server / shared), мир не меняет.

## Формат файла

`<мод>/locale/uk.json` (UTF-8, кириллица как есть; BOM допускается):

```json
{
  "UI": {
    "ATTACK": {
      "TITLE": "Авіаудар",
      "DAMAGE": "Завдає {damage} шкоди"
    }
  },
  "UNITS": { "one": "{count} вояк", "few": "{count} вояки", "many": "{count} вояків", "other": "{count} вояка" }
}
```

- Вложенность = ключ через точку: `UI.ATTACK.TITLE`. Плоский `"UI.ATTACK.TITLE": "..."` тоже можно.
- Объект, где все ключи — `zero/one/two/few/many/other` и есть `other`, — это **plural**, а не раздел.
  Форма выбирается по `params.count` и правилам языка (`ru/uk/pl/cs/fr/en/ja...`).
- Массивы разворачиваются в `KEY.1`, `KEY.2`...
- JSON разбирается как данные. Ничего не исполняется (`load` не используется).
- Ошибка JSON называет файл, строку и столбец (`my_mod/locale/ru.json:3:7: ',' or '}' expected`).
  Загрузка при этом **не кидает**: возвращает `false` и текст, остальные языки грузятся.

## API

| вызов | что делает |
|---|---|
| `locale.loadMod(modId, opts)` | читает все языки мода, запоминает источник для `reload` |
| `locale.get(key, params, default)` | строка; нет ключа → `default` → сам `key`; никогда не кидает |
| `locale.has(key)` | есть ли строка в цепочке языков |
| `locale.language()` / `setLanguage(lang)` | текущий язык (по умолчанию из `gProfile.lang`); `setLanguage(nil)` — снова из игры |
| `locale.setFallback("en")` или `{ "uk", "en" }` | запасные языки |
| `locale.reload(modId)` / `unload(modId)` | перечитать / забыть |
| `locale.list(modId)` | загруженные языки; без аргумента — загруженные моды |
| `locale.bind(modId)` | объект `get/has/bundle/list/reload`, привязанный к моду |
| `locale.use(modId)` | мод по умолчанию для коротких ключей |
| `locale.bundle(modId, { prefix, lang, params })` | плоская таблица строк для страницы CEF (ui.rpc / `game.api`) |
| `locale.loadText(modId, lang, json)` / `loadTable(modId, lang, tbl)` | язык из строки / из Lua-таблицы |
| `locale.format(tpl, params)`, `locale.escape(text)`, `locale.plural(lang, n)` | подстановка, экранирование, категория числа |
| `locale.warnings([modId])`, `locale.missing()` | дубли ключей и ошибки JSON; ключи без перевода |
| `locale.parseJson(text, name)` | сам разбор JSON с позицией ошибки |

## Порядок поиска

1. Текущий язык → его базовый (`pt-br` → `pt`) → fallback-языки по порядку → `default` → ключ.
2. Namespace мода. Полный ключ `my_mod.UI.ATTACK.TITLE` ищется в `my_mod`. Короткий `UI.ATTACK.TITLE` — сначала
   в моде из `locale.use()` / `locale.bind()`, потом во всех остальных по алфавиту id (одинаково на всех машинах).
   Два мода с одинаковым `UI.ATTACK.TITLE` друг друга не перезаписывают.

## Подстановка

- `{name}` из `params`; вложенное `{unit.name}`; `{{` и `}}` — буквальные скобки.
- Нет параметра — `{name}` остаётся в тексте (видно, чего не хватило).
- Подставленное значение повторно не разбирается, `%` в нём безопасен.
- Тексту игрока перед подстановкой в чужой шаблон: `locale.escape(text)`.

## Дубли и предупреждения

Повторный ключ в одном JSON-файле (`"A"` дважды, либо `"UI.X"` и вложенный `UI → X`) даёт предупреждение
`файл:строка:столбец: duplicate key 'A' (first at line N); the last value wins` — в `locale.warnings()` и в лог мода.
Одно и то же предупреждение дважды не пишется.

## Пользовательские переопределения

Если в окружении есть `store`, поверх строк мода кладётся `modloader/data/<mod>/locale_<язык>.json`
(тот же формат): игрок может поправить перевод, не трогая мод.

## Как подключить мод

```lua
-- shared.lua / client.lua
locale.loadMod(mod.id, { source = mod })      -- нужен mod.read (см. ниже); можно и без него:
locale.loadMod(mod.id, { strings = { ru = require("locale_ru"), en = require("locale_en") } })

local L = locale.bind(mod.id)
ui.label(L.get("UI.ATTACK.TITLE"))
-- до открытия страницы CEF:
web.open("hud"); bridge.post("hud", json.encode(L.bundle({ prefix = "UI." })))
```

## Файлы мода

`mod.read(relpath)` (нативная, `core/ModFile.cpp`) читает файл строго внутри папки мода: без `..`, дисков и абсолютных путей,
symlink/junction наружу не пускают, до 1 МБ; возвращает текст или `nil, "причина"`. `locale.loadMod(mod.id, { source = mod })`
берёт `locale/*.json` через неё. Если нужного файла нет, остальные пути прежние: `opts.read`, `opts.strings`,
`locale.loadText`, `store`. Точные значения `gProfile.lang` в игре не проверены — `locale.normalize` понимает и `ru`,
и `Russian`, и `ru-RU`.
