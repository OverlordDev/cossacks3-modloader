# Отчёт: locale и diplomacy

Дата: 2026-10-08, ночная работа. Только Lua; C++ не трогал, всё нужное для него — в разделе «Что нужно в C++». Не коммитил и не пушил.

## Что добавлено

| что | где |
|---|---|
| `locale` — локализация модов из JSON | `api/86_locale.lua`, стенд `tools/api_test/locale_test.lua`, документ `LOCALE.md` |
| `diplomacy` — союз / нейтралитет / война / перемирие | `api/87_diplomacy.lua`, стенд `tools/api_test/diplomacy_test.lua`, документ `DIPLOMACY.md` |
| Подключение стендов | `tools/api_test/run.lua` (блок перед итоговой строкой, по образцу `core_api_test`) |
| Отпечаток дипломатии в Desync Watchdog | `builtin/desync_watchdog/client.lua` (6 строк, под `pcall`) |
| Документация | строки в `api/README.md`, разделы 4.58 и 4.59 в `AI_MODDING_REFERENCE.md`, `LOCALE.md`, `DIPLOMACY.md` |

Номера модулей: 80 и 81 уже занял поток «Ядро API» (`80_objects_on.lua`), поэтому мои — **86** и **87**. Следующие свободные после них: 88+.

### locale

- `locale.get/has/language/setLanguage/setFallback/reload/list/loadMod/loadText/loadTable/bind/use/bundle/unload/warnings/missing/format/escape/plural/normalize/parseJson`.
- Свой строгий разбор JSON: ошибка с `файл:строка:столбец` (столбец в символах UTF-8), \u-escape и суррогатные пары, BOM, лимит 1 МБ, глубина 32, проверка UTF-8, **предупреждение о повторном ключе** (в т.ч. «UI.X» плоский + вложенный). Содержимое JSON не исполняется (`load` не используется).
- Вложенные ключи через точку, `{placeholder}` (вложенный `{a.b}`, `{{`/`}}` как буквальные скобки, повторно не разбирается, `%` безопасен), plural-формы (`one/few/many/other`, правила для ru/uk/pl/cs/fr/pt/en/ja и др.).
- Fallback: текущий язык → базовый (`pt-br`→`pt`) → fallback-список → `default` → ключ.
- Namespace мода: полный ключ `my_mod.UI.ATTACK.TITLE`, короткий — в текущем моде (`use`/`bind`), затем по алфавиту id; два мода не перезаписывают друг друга.
- `locale.bundle(modId, {prefix, lang, params})` — плоская таблица для страницы CEF (для будущего `ui.rpc`), `ensure` — загрузка до открытия страницы.
- Пользовательские переопределения `modloader/data/<мод>/locale_<язык>.json` через `store.read`.

### diplomacy

- `set` (симметрично / `asymmetric`, несколько целей), `get`, `canAttack`, `isHostile`, `isAlly`, `state`, `truce` (`duration`, `shareVision`, `showAsAlly`, `cancelQueuedAttacks`, `after`), `endTruce`, `shareVision`, `shareControl`, `onChange` / `offChange` / `offOwner`.
- `team` игрока не трогаем. Без явных правил: одна команда — союз, разные — война.
- Защита приказов: `unit.order` (`attackobj`) и `player.order` (`attack`) возвращают `true` → приказ отменяется. Включается сама при первом изменении отношений. Проверки `checkOrder` и `checkDamage` доступны и мод-коду.
- Защита урона из Lua: `checkDamage` + необязательная компенсация `guard{ damage = "refund" }` (возвращает hp после удара; смертельный не вернуть). Настоящий блок — в C++.
- Отмена уже отданных атак при союзе/перемирии (один обход объектов пары, `orders.cancel`).
- Перемирие по игровому времени (`native.GetGameTime`, не `os.clock`), само заканчивается на `game.tick`, возвращает прежние отношения или `after`.
- Multiplayer: команды `{kind, seq, tick, source, a, targets, relation, duration}`, повтор и старые `seq` отбрасываются, `onCommand` (транспорту) + `apply` (приём), `hash` / `fingerprint` (в Desync Watchdog), журнал `journal`, очередь событий (callback из callback не вкладывается, цепочка >64 обрывается, ошибка callback глушится), `snapshot`/`restore`, `link(savedata)`+`load`, сброс на `game.end`/`game.menu`.

## Что проверено

- Облачный прогон `api/run.lua` на Lua 5.4 (тот же стенд, что гоняет `python tools/run_tests.py`): locale **157/157**, diplomacy **189/189**, весь `run.lua` **1415/1415, failed 0** (вместе со стендами потока «Ядро API»).
- Стенды проверены «на ложь»: намеренно ломал код (регистр перемирия, срок, повтор `seq`, plural-правило, разбор запятой) — стенд падал; один пропущенный случай (повтор именно последней команды) нашёл и добавил тест.
- `check_api_modules.py` — модули 86/87 упомянуты в стендах, номера не повторяются; `check_returns.py`, `luareturns.py` — зелёные; `modcheck` на `builtin/desync_watchdog` — только отсутствие `check_pascal.py` в облачной копии (на ПК он есть).
- Тесты покрывают: симметрию/асимметрию, перемирие по времени и досрочное, блокировку приказа (unit.order / player.order), `checkDamage` и refund, отмену атак, `seq`/повтор, «две машины» (одинаковый отпечаток после `apply` тех же команд), сейв (`snapshot`/`link`), очистку подписок на `game.end`/`game.menu`/`offOwner`, клиент без `game.exec`; для locale — JSON-ошибки с позицией, UTF-8 и кириллицу, fallback, вложенные ключи, `{placeholder}`, plural (uk/ru/pl/en), дубли, namespace, `reload`, переопределения.

## Гейт на ПК (`python tools/run_tests.py`)

Прогнан на ПК в 2026-10-08 ночью: все наборы зелёные, **кроме одного теста потока «Ядро API»**: `FAIL core: tx: текст ошибки сохранён: got false, want true` (набор «core api modules (78+)», 204/205; это `world.transaction`, не locale и не diplomacy; core-стенд в `run.lua` идёт раньше моих и от них не зависит). Мои стенды на ПК: **locale 157/157, diplomacy 189/189**; синтаксис Lua (115 файлов), модули api (78 файлов), события, modcheck и builtin-моды (в т.ч. `desync_watchdog` с моей правкой), мост страницы — ок. Итог гейта красный только из-за tx-теста; когда поток «Ядро API» его чинит — гейт позеленеет без правок с моей стороны.

## Что нужно в C++ (в код C++ не лез)

1. **`mod.read(relpath)`** — рядом с `mod.path`/`mod.files` в `core/LuaHost.cpp` (~15 строк): читать файл строго внутри папки мода, без `..`/`:`/абсолютных, до 1 МБ, вернуть строку или `nil, err`. Без него `locale.loadMod` не может сам прочитать `locale/*.json` (в Lua нет `io`); сейчас работают `opts.read`, `opts.strings`, `locale.loadText`.
2. **Привязка к моду**: подставлять в окружение мода `locale` уже связанный через `locale.bind(mod.id)` (как сделано для `screens.bind`), и вызывать `locale.unload(mod.id)` при выгрузке мода / `.reload`; `diplomacy.offOwner(mod.id)` — там же.
3. **Урон**: событие `unit.damage` приходит после удара. Нужен гард в точке нанесения урона (рядом с `_misc_DoDamage`), который зовёт `diplomacy.checkDamage(attacker, target)` и отменяет удар.
4. **Показ союзников союзными, общий туман, общий контроль**: сейчас только флаги `visionShared`/`controlShared`. Само раскрытие и управление — нативы/движок.
5. **Игровой ИИ** (скрипты ИИ движка): их выбор цели диплома не знает; нужен хук (или патч) на проверку «враг ли».
6. **Сеть**: команды дипломатии должны ходить как lockstep-команды с tick/seq. Сейчас они считаются в shared-коде каждой машины одинаково; готовые точки — `diplomacy.onCommand` / `diplomacy.apply`.
7. **Язык игры**: проверить, какие строки лежат в `gProfile.lang` (`locale.normalize` понимает `ru`, `Russian`, `ru-RU`, но реальные значения не проверены).

## Что проверить в игре

1. Печатает ли `profile.get("lang")` то, что понимает `locale.normalize` (`locale.language()` в консоли в русской, английской, украинской версии).
2. Что обработчик из `api`-модуля (базовое окружение) на `unit.order` действительно может **отменить** приказ (`return true`) — по документации так, но подписчик в `api`, а не в моде. Проверка: `diplomacy.set(0,1,"ally")` в shared-моде, потом приказ атаки на юнита игрока 1 — должен быть отменён.
3. Что `objects.get(h, "pl")` отдаёт владельца (индекс игрока), а `objects.get(h, "trghnd")` — цель; на них держится защита приказов и отмена атак.
4. Что `player.order` с `kind="attack"` несёт хендл цели в `target` и `players.me()` — это владелец выделенных юнитов.
5. Что `orders.cancel(h)` реально снимает приказ атаки (для `cancelQueuedAttacks`).
6. Перемирие по времени на двух машинах: `native.GetGameTime()` одинаково на обеих — иначе срок разойдётся.
7. Desync Watchdog в сетевой партии: ключ `diplomacy` в отпечатке одинаков, пока отношения меняются в shared-коде.
8. Игрок видит локализованные строки: `locale.loadMod(mod.id, {strings=...})` из своего мода и `L.bundle` отдаётся странице.

## Ограничения и решения, которые принял сам

- Номера 86 и 87 вместо 80 и 81 (занято потоком «Ядро API»).
- `neutral` = атака по приказу разрешена, но ИИ такую цель не выбирает (`isHostile` только при `war`) — это моя трактовка, в заказе не расписано.
- Явный `set` на паре во время перемирия прекращает перемирие (иначе `set war` молча не работал бы).
- Событие `unit.damage` блокировать не умеет, поэтому refund — опциональный и по умолчанию выключен.
- `AI_MODDING_REFERENCE.md`, `api/README.md` и `run.lua` — общие файлы; перед правкой перечитывал и проверял `mtime` при записи. Если поток «Ядро API» добавляет свои строки в README, они должны оказаться рядом с моими (после строки `77_cine`).
- Ничего не коммитил и не пушил.
