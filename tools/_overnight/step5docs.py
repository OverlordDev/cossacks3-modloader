import sys, os
sys.path.insert(0, os.path.dirname(__file__))
from pp import patch
os.chdir(os.path.join(os.path.dirname(__file__), '..', '..'))

patch('AI_MODDING_REFERENCE.md', '''game.run(code)                        -- асинхронно, без результата. server/shared''',
      '''game.execIn("map", code, arg)         -- как game.exec, но в игровой state machine партии ("gui" — как exec). server/shared.
                                      -- ЭКСПЕРИМЕНТ, в игре не проверено; нет партии — ошибка
game.run(code)                        -- асинхронно, без результата. server/shared''')

patch('AI_MODDING_REFERENCE.md', '''Pascal в `game.exec`: переменные объявляются по месту''',
      '''`orders.useMapSm = true` (api/38_orders.lua) отправляет приказы через `game.execIn("map", ...)`; при ошибке компиляции
или отсутствии партии приказ уходит прежним путём, `orders.mapStats()` показывает счётчики. По умолчанию выключено.
Если в `modloader.log` пишется "Pascal: script does not compile: state 'ModLoader.Call.N'", там же будут код с номерами
строк, первая строка, на которой код перестаёт компилироваться, и сообщения движка; сводка по состояниям — `.scripts` в dev-консоли.

Pascal в `game.exec`: переменные объявляются по месту''')
print('ok')
