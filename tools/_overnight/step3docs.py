import sys, os
sys.path.insert(0, os.path.dirname(__file__))
from pp import patch
root = os.path.join(os.path.dirname(__file__), '..', '..')
os.chdir(root)

patch('Modloader For Cossacks 3/core/WebUi.cpp', '''        "players.list", "players.me", "players.resources", "map.info", "map.settings",''',
      '''        "players.list", "players.me", "players.resources", "map.info", "map.settings",
        "state.get", "state.read", "state.list", "state.type", // только чтение; state.set со страницы нельзя''')

patch('AI_MODDING_REFERENCE.md', '''   Страница CEF (`game.api` в JS) может всё — через неё клиентский HUD получает данные зданий.''',
      '''   Страница CEF (`game.api` в JS) видит только фиксированный список функций (чтение состояния, камера, сохранения,
   профиль — см. §4.13): клиентский HUD получает через него данные зданий, а всё, что меняет мир, делается через
   `ui.rpc` (метод в Lua мода) — иначе со страницы обходилась бы дисциплина lockstep.''')

patch('AI_MODDING_REFERENCE.md', '''const v = await game.api('buildings.info', handle);   // любая функция api: 'модуль.функция', аргументы — как в Lua
await game.api('state.set', 'gProfile.sndmaster', 0.5);
await game.tag('EventMainMenu', 104);                  // нажать родную кнопку (состояние, тэг)
await game.exec('ShowSettings');                       // запустить состояние интерфейса
const r = JSON.parse(await game.lua('1 + 1'));        // код Lua: выражение или оператор, ответ — JSON-строка
game.log('text');   game.close();   await game.files('img');
```

Ошибка в `game.api` — исключение (Promise reject) с текстом ошибки Lua.
Код страницы (`game.api`, `game.lua`) выполняется в окружении консоли модлоадера (сторона server),
а не в окружении мода: глобальные переменные и функции мода со страницы не видны. Мод и страница
обмениваются данными через api-функции, `web.eval(...)` (Lua → страница) и глобальные таблицы игры.
`game.lua` доступен только локальным страницам (из папки мода).''',
      '''const v = await game.api('buildings.info', handle);   // функция из белого списка, аргументы — JSON (как в Lua)
const cam = await game.api('camera.pos');
await game.tag('EventMainMenu', 104);                  // нажать родную кнопку (состояние, тэг)
await game.exec('ShowSettings');                       // запустить состояние интерфейса
game.log('text');   game.close();   await game.files('img');
```

Ошибка в `game.api` — исключение (Promise reject) с текстом ошибки Lua или отказа.

**Что страница может и чего не может.** Страница — недоверенный код (HTML мода, текст из сети), поэтому
произвольного Lua у неё нет: `game.lua(код)` отвечает отказом. Это сделано намеренно — через такую дырку
текст на странице (чат, описание мода) превращался бы в код с правами консоли.

| страница | `game.api` | `game.lua` | `game.tag/exec/files`, `ui.rpc` |
|---|---|---|---|
| не `file://` (сайт, iframe с чужого адреса) | нет | нет | нет (только `log/close/keyboard`) |
| страница мода (`modloader/mods/<id>/web`) | только список ниже | нет | да |
| встроенная (`modloader/builtin`, `modloader/web`) | список + `hub.*` | только в режиме разработчика | да |
| встроенная + режим разработчика (`dev.txt`) | любая функция api | да (консоль инспектора) | да |

Список для страниц модов (`kPageApi` в `core/WebUi.cpp`): `profile.get/all/set/save`, `options.get/set`,
`saves.list/load/delete`, `saves.replays.list/load`, `players.list/me/resources`, `map.info/settings`,
`buildings.list/selected/info/canPlace`, `camera.pos/gamePos/target/position/moveTo/stop/follow/followed/limits/getLimits/height`,
`world.cursor/pos`, `minimap.isVisible/textureSize/pos/zoom/getZoom/frustum/count`, `state.get/read/list/type`,
`bridge.post`. Всё остальное (в том числе `state.set`, `buildings.produce`, `orders.*`, `world.spawn`, `game.*`,
`native.*`) со страницы не вызывается: нужную логику мод регистрирует как метод `ui.rpc` в своём Lua
(`ui.rpc.handle("имя", function(args) ... end)`, на странице `await game.rpc("имя", args)`), где он сам решает,
что делать на клиенте, а что отправить серверу через `net.send`. Отказ пишется в `modloader.log` один раз на вызов.
Код `game.api` выполняется в окружении консоли модлоадера (сторона server), а не в окружении мода: глобальные
переменные и функции мода со страницы не видны.''')

patch('DOCUMENTATION.md', '''- `window.game` в JS: `game.api(имя, ...)` — вызвать функцию api (ответ — объект),
  `game.tag(состояние, тэг)` — нажать родную кнопку, `game.exec(состояние)`, `game.lua(код)`, `game.close()`.''',
      '''- `window.game` в JS: `game.api(имя, ...)` — вызвать функцию api из белого списка (`kPageApi` в `core/WebUi.cpp`,
  аргументы уходят JSON-ом, ответ — объект), `game.tag(состояние, тэг)` — нажать родную кнопку,
  `game.exec(состояние)`, `game.close()`. `game.lua(код)` — только для встроенных страниц в режиме разработчика
  (консоль инспектора); страницам модов произвольный Lua запрещён, их логика — через `ui.rpc`.
  Доверие считается по адресу кадра, приславшего запрос: страница не из `file://` ничего не вызывает.''')

patch('api/README.md', '''const list = await game.api('saves.list');          // [{ name, date }, ...]
await game.api('profile.set', 'sndmaster', 0.5);    // любые аргументы, ответ — объект
const slot = await game.api('state.read', 'gMap.players[0]');
```

`game.api('a.b', x, y)` вызывает в игре функцию `a.b(x, y)` и возвращает результат через JSON.''',
      '''const list = await game.api('saves.list');          // [{ name, date }, ...]
await game.api('profile.set', 'sndmaster', 0.5);    // аргументы — JSON, ответ — объект
const slot = await game.api('state.read', 'gMap.players[0]');
```

`game.api('a.b', x, y)` вызывает в игре функцию `a.b(x, y)` и возвращает результат через JSON — но только если `a.b`
есть в белом списке страниц (`kPageApi` в `core/WebUi.cpp`: чтение состояния, камера, сохранения, профиль). Остальное
со страницы не вызывается: логику, которая меняет игру, мод оформляет как метод `ui.rpc` в своём Lua.''')
print('ok')
