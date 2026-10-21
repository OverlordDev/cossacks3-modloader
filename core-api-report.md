# Отчёт: components, objects.on, world.transaction, abilities.v2 (ночная работа, только Lua)

Ничего не закоммичено и не запушено. Игра не запускалась: всё проверено на подставном движке
(`tools/api_test/fake_game.lua` + стенд `tools/api_test/core_api_test.lua`).

## Что добавлено

| файл | что |
|---|---|
| `api/78_objid.lua` | стабильный ID объекта `"o12"` поверх хендла: `objects.id/idOf/byId/forget/reset/idNumber`. ID выдаётся по `unit.spawn`/`building.spawn`, снимается по `*.destroy`, повторный spawn того же хендла забывает старый объект, смерть без события ловит `objects.alive`, `game.end`/`game.menu` сбрасывают всё |
| `api/79_components.lua` | `components`: `register` (схема, defaults, version, migrate, side shared/server/client, owner), `add/get/set/update/remove/has/list/copy/info/query/count`, `onAdd/onRemove/onChange/off/offOwner/unregisterOwner`, `save/restore` (миграции), `hash` (FNV-1a для Desync Watchdog), `clear`. `get` отдаёт read-only прокси; лимиты 4096 байт / глубина 4 / 256 записей; колбэки изолированы `pcall`, рекурсия обрезана на 8 |
| `api/80_objects_on.lua` | `objects.on/onSpawn/onDestroy/onDeath/onMove/onStateChange/watch/off/offOwner/offGroup/track/subscriptions/snapshotOf`; фильтры sid/type/player/kind, `once/owner/priority/group`, snapshot-копия + `ctx`, очередь событий (вложенные не вклиниваются, > 4096 за разбор — обрыв), `onMove`: throttle + distance (отложенный конец движения не теряется), опрос не более `objects.onConfig.budget`=50 объектов за такт, 20 ошибок подряд отключают подписку |
| `api/81_transaction.lua` | `world.transaction(fn, {label, mod, player, side})`: две фазы (обратимые сразу + откат, необратимые в commit), `tx.requireResource/removeResource/addResource/spawn/addComponent/setComponent/removeComponent/addStatus/reversible/applyDamage/irreversible/afterCommit/onRollback/fail`; статусы `committed / rolled_back / partial_failure / rejected`; ID `tx<N>`; вложенность → `rejected`; `tx` после завершения мёртв; журнал `log()`, `onFinish`, `link{...}` для подмены ресурсов/spawn/damage |
| `api/82_abilities_v2.lua` | `abilities.v2.define/fire` (alias `register/use`), `can`, `cancel`, `cancelCaster`, `state`, `status`, `request/handleRequest` (клиент → сервер), `log`, `onResult`, `link`. Цели unit/building/point/area/self/direction, дальность, стоимость, заряды с восстановлением, кулдаун, `castTime` (casting → finished/cancelled), статусы, урон через старый `abilities.fire`, структурированный результат `{ok, reason, ability, tick}`. Старый `21_abilities.lua` не тронут |
| `tools/api_test/core_api_test.lua` | стенд (подключён из `run.lua` отдельным `dofile`; модули 78+ грузятся внутри стенда, иначе настоящий `20_objects` меняет поведение остальных тестов) |
| `tools/api_test/run.lua` | три строки: подключение стенда и вывод счёта |
| `AI_MODDING_REFERENCE.md` | раздел 4.57 перед «5. Замена файлов» |

## Что проверено

`python tools/run_tests.py` → «все проверки пройдены». Строка стенда: `api: 62 module(s), 1586 passed, 0 failed`;
из них системные модули (78–82): `core api modules (78+): tests 312/312`. Гейт `check_api_modules` (номера, покрытие стендом,
глобальные имена) зелёный: 79 файлов.

Намеренные поломки (стенд должен падать): забыть `forget` при повторном spawn, инвертировать приоритет, снять budget, убрать
throttle, снять `MAX_DRAIN` (стенд зависает — обнаруживается), убрать `partial_failure` при применённом необратимом, снять
защиту вложенных транзакций и «tx после завершения», убрать дедупликацию `seq`, проверку владельца caster, возврат при
`execute_error`, проверку зарядов, `client_side`. Все ловятся. Одна проверка throttle сначала не ловила (мешала distance) — переписана.

## Что нужно проверить в игре

- что `unit.spawn`/`unit.destroy`/`unit.death` приходят с хендлом первым аргументом и порядок обработчиков (objid подписывается первым);
- ключ объекта между сейвами: `components.save/restore` берут `TObj.id` по умолчанию — **постоянство `id` между сейвами не проверено**;
- `objects.pos` и `native.GetGameObjectStateNameByHandle` как источники для `onMove/onStateChange` (стоимость опроса при 1000+ объектов);
- поле `pl` у `TObj` как владелец (фильтр `player`, проверка `not_owner`);
- `world.destroyNow` как откат `tx.spawn` (подписчики `unit.spawn` уже увидят объект);
- Pascal-код урона в транзакциях (`_misc_DoDamage(src, h, d, -1, 0)` через `ML_ARG`, по образцу `38_orders`/`17_balance`);
- что в api-окружении `events.on("game.tick")` работает для `80_objects_on`/`82_abilities_v2` (ленивые подписки);
- работа обработчиков в lockstep: одинаковый порядок ID и транзакций на двух ПК.

## Что требует C++ (не сделано)

- **Сетевая команда и журнал** для abilities и транзакций (source player, effective tick, sequence ID, Desync Watchdog): сейчас
  `abilities.v2.request/handleRequest` — только Lua-обвязка над `net`, `components.hash()` и `world.transaction.onFinish` дают
  данные для watchdog, но сами в него не подключены.
- **Видимость точки/цели** для `requireVisible`: в api нет натива «видит ли игрок точку»; сейчас нужна подмена `link{ visible = fn }`.
- **Определение хоста против shared** (`side = "server"` в транзакции только записывается).
- **Сохранение компонентов в сейв без `savedata` мода** и устойчивый ключ объекта между сейвами.
- События `object.state`/`object.position` в `EVENT_CATALOG` не добавлены (каталог сверяется с C++, `check_events.py`): они живут в `objects.on`
  как Lua-события.

## Ограничения

- Подписки `objects.on` видят только объекты, появившиеся после подписки (или `objects.track`/`opts.scan`); `destroy` для необслуженных нет.
- `tx.spawn` откатывается `destroyNow` — это не «как будто не было»: события spawn уже ушли.
- Системные callback-группы `onTick/onSpawn/onDeath/onDamage/onOrder` у components из заказа не делались (для них есть `objects.on`).
- Остальные части заказа (diplomacy, locale, ui.rpc, inspector) — не мои, в этой работе не трогались.

## Фиксы по ночному ревью (третья волна)

- **`api/78_objid.lua`:** ID больше не зависит от порядка обращений. Объекты, которых видел spawn, получают `o<N>` (счётчик идёт только по событиям игры); остальные — `x<хендл>.<поколение>`, где поколение — сколько раз хендл забывали. `components.hash()` теперь одинаков при любом порядке `objects.id`. Допущение «в lockstep у объекта на всех машинах один хендл» **в игре не проверено**. `objects.idNumber` даёт ключ сортировки для обоих видов.
- **`api/82_abilities_v2.lua`:** каст хранит стабильные ID caster и цели; на каждом тике и перед execute проверяется `objects.byId(id) == handle`. Хендл достался другому объекту → отмена `caster_died` / `target_dead`, effect не применяется.
- **`api/81_transaction.lua`:** откат `spawn`, `addComponent/setComponent/removeComponent`, `addStatus` и проверка цели `applyDamage` в commit идут по ID, а не по сырому хендлу; на переиспользованном хендле чужой объект не трогается (для урона — `commit_failed`).
- **`api/80_objects_on.lua`:** имя события строилось через `rec.kind .. "."`; у объектов из `track`/`scan` kind неизвестен, и доставка падала. Теперь имя `object.<тип>`. Разбор очереди обёрнут в `pcall`: сбой логируется, `draining` сбрасывается, доставка идёт дальше. Подписки с фильтром kind получают и объекты неизвестного kind (мягкая проверка).
- **Тесты:** 18 новых проверок в `tools/api_test/core_api_test.lua` (всего 330 в стенде 78+, `api: 1781 passed, 0 failed`). Для каждого фикса мутация (откат правки) даёт красное: ленивый счётчик ID, `rec.kind ..`, снятие `pcall` в drain, проверка по `alive` вместо ID в касте/цели, `if true` в откате spawn, откат компонента по хендлу, проверка цели по `alive` в commit.
