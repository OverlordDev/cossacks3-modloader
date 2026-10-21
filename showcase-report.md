# Отчёт: мод api_showcase

Ничего не закоммичено и не запушено. Мод лежит в `examples/mods/api_showcase/` (по правилам проекта `examples/mods/**` не коммитится).

## Что в моде
- `manifest.lua` (выключен, `multiplayer = "required"`), `server.lua`, `client.lua`, `strings.lua`, `web/showcase.html`, `README.md`.
- **components:** `showcase_vet` (kills/level/xp), `onChange`, чтение через прокси, запись через `update`.
- **objects.on:** `onSpawn` выдаёт компонент юнитам игрока 0, `onDeath`, `onMove` с throttle/distance, очистка `offOwner`.
- **abilities.v2:** `showcase_strike` (цена, кулдаун, 2 заряда, урон по кругу), запрос клиента через `handleRequest`.
- **world.transaction:** «купить уровень» (списать золото + поднять уровень, откат при сбое).
- **diplomacy:** `truce(0, 1, {duration = 60})`, `onChange`.
- **locale:** `locale.loadMod` с `strings` (таблица ru/en) и `locale.bind`.
- **ui.rpc:** `handle`/`on`/`emit` на клиенте, страница зовёт `game.rpc`/`game.emit`.
- Клавиши: F5 удар, F6 покупка, F7 перемирие, F8 страница.

## Чего нет в соседних api и как обошёл
- **locale:** чтение `locale/<язык>.json` из файлов мода нужно нативным `mod.read`, его нет. Строки подключены таблицей Lua (`strings.lua`).
- **abilities.v2:** точечной видимости в api нет; `requireVisible` в моде не используется.
- **economy:** `economy.link(savedata)` обязателен; ресурс — абстрактный `showcase_gold`, не игровое золото.
- Остальное использовано только то, что есть в `api/83_uirpc.lua`, `86_locale.lua`, `87_diplomacy.lua`.

## Что проверено
- `python tools/modcheck.py examples/mods/api_showcase` → «api_showcase: чисто».
- `python tools/run_tests.py` → «все проверки пройдены».
- В игре не запускалось.

## Что смотреть в игре
- Видны ли `components`, `objects`, `world.transaction`, `abilities.v2`, `locale`, `diplomacy`, `economy` как глобалы в окружении мода (modcheck это не проверяет).
- `game.playerIndexOf(from)` и `economy.set` на старте партии.
- Что `diplomacy.truce` меняет отношение с ИИ и возвращает его через 60 с.
- Страница F8: открывается и получает `game.rpc`; не конфликтует с другими страницами CEF (одна страница на все моды).
- Ответ `showcase.result` на клиенте при отказах (`cooldown`, `no_charges`, `insufficient_resource`).
