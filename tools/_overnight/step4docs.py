import sys, os
sys.path.insert(0, os.path.dirname(__file__))
from pp import patch
os.chdir(os.path.join(os.path.dirname(__file__), '..', '..'))

patch('api/README.md', '''| `90_call.lua` | `api_call` — вход для страниц (`game.api` в JS) |''',
      '''| `83_uirpc.lua` | `ui.rpc` — методы и события между страницей CEF и Lua мода (`handle/on/emit/call/bind`); без eval, только имя + JSON (client) |
| `90_call.lua` | `api_call` — вход для страниц (`game.api` в JS) |''')

patch('AI_MODDING_REFERENCE.md', '''Код `game.api` выполняется в окружении консоли модлоадера (сторона server), а не в окружении мода: глобальные
переменные и функции мода со страницы не видны.''',
      '''Код `game.api` выполняется в окружении консоли модлоадера (сторона server), а не в окружении мода: глобальные
переменные и функции мода со страницы не видны.

**ui.rpc — обмен страницы и Lua мода** (`api/83_uirpc.lua`, client). По проводу ходят только имя и JSON-данные,
никакой код не исполняется; страница вызывает то, что мод сам зарегистрировал:

```lua
-- client.lua
ui.rpc.handle("my_mod.getInfo", function(args) return { hp = 5, id = args.id } end)   -- метод (страница ждёт ответ)
ui.rpc.on("my_mod.buy", function(data) net.send("my_mod.buy", data) end)             -- событие от страницы
ui.rpc.emit("my_mod.update", { gold = 10 })                                          -- событие странице (false — страницы нет)
ui.rpc.call("my_mod.pageMethod", { x = 1 }, function(ok, result) end)                -- метод страницы, ответ в колбэк
local rpc = ui.rpc.bind("my_mod")                                                    -- то же, к именам добавляется "my_mod."
```

```js
const info = await game.rpc('my_mod.getInfo', { id: 5 });   // ошибка метода = исключение
game.emit('my_mod.buy', { unit: 'musketeer' });             // без ответа
game.on('my_mod.update', (data) => { /* ... */ });          // события из ui.rpc.emit
game.expose('my_mod.pageMethod', async (args) => result);   // метод, который зовёт ui.rpc.call
```

Имена — буквы, цифры, `_ . : -`, до 64 знаков; называйте `<id мода>.<метод>`. Сообщение — до 256 КБ. Метод выполняется
синхронно в главном потоке игры. События Lua → страница, посланные до загрузки страницы или до `game.on`, теряются:
страница сообщает о готовности сама (`game.emit('my_mod.ready')`). Всё, что меняет мир, всё равно идёт через `net.send`
на сервер — `ui.rpc` не обход lockstep. Страницы не из `file://` `ui.rpc` не получают.''')
print('ok')
