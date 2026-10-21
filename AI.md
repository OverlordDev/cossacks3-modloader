# Scripted AI Framework — ИИ на Lua

Три слоя, каждый пригодится отдельно:

| модуль | что это | где работает |
|---|---|---|
| `bt` (`api/73_bt.lua`) | деревья поведения: sequence/selector/parallel, декораторы, cooldown/timeout/wait | везде (чистый Lua) |
| `utility` (`api/74_utility.lua`) | utility-ИИ: оценки с кривыми, выбор лучшего варианта с инерцией | везде (чистый Lua) |
| `bot` (`api/75_bot.lua`, `76_bot_doctrines.lua`) | **ИИ-командир**: сам строит, копит армию, собирает отряды, нападает волнами, обороняется, отступает | shared/server (отдаёт приказы) |

Демо без единой строчки логики: `examples/mods/bot_skirmish` — боты на всех ИИ-слотах партии.

## Бот за минуту

```lua
-- shared.lua мода (manifest: shared = "shared.lua", multiplayer = "required")
events.on("game.start", function()
    bot.attachAll{ doctrine = "balanced", difficulty = "normal" }   -- всем ИИ-игрокам
    -- или одному: bot.create(3, { doctrine = "rusher", difficulty = "hard" })
end)
```

Состояние в консоли: `.lua show(bot.snapshot())`, текст — `bot.dump(3)`.

## Что делает бот

Каждые `thinkEvery` секунд игры (по сложности 0.75–3 с) бот проходит цикл:

1. **Восприятие.** Читает свои юниты и здания, ресурсы, вражеские объекты. Определяет «дом» (центр поселения `…cen`) и
   префикс нации (`ukrcen` → `ukr`), чтобы строить `ukrbar`, `ukrsta`, `ukrart`…. Роль юнита берётся из имени
   (`bot.classify`): рабочий, пехота, стрелок, кавалерия, артиллерия, поддержка, флот. Уровни знаний: `perfect`
   (знает всё) и `sight` (видит врага только возле своих объектов; увиденные вражеские здания помнит).
2. **Отряды.** Боевые юниты делятся на отряды до `squadSize`; потери пересчитываются, пополнение идёт в самый малый отряд.
3. **Решение (utility-ИИ).** Режим из четырёх: `buildup` (копить), `attack` (волна на цель), `defend` (враг на своей
   территории), `retreat` (атака провалилась). Оценки считаются по соотношению сил, готовности к волне, угрозе дому, времени
   и характеру доктрины; есть инерция (бот не мечется) и «реакция» (на слабых уровнях нападает не сразу).
4. **Макро.** Порядок строительства из доктрины (`build`), потом производство: рабочие до `workers(t)`, армия до
   `armyTarget(t)` по долям `composition`; из зданий выбирается то, что умеет нужную роль и по карману.
5. **Микро.** `attack` — отряды, набравшие `minSquad`, идут `attackMove` на цель (ближайшее здание ближайшего или слабейшего
   врага, центр поселения — в последнюю очередь), маленькие ждут у точки сбора; `defend` — на врага у дома; `retreat` — домой.
   Приказы идут через бюджет `orderBudget` (юнитов за мышление) — сотня приказов за кадр лагает, поэтому лишнее переносится.

## Определённость в сети (lockstep)

Бот работает у **всех** игроков одинаково, поэтому:
* время — игровое (`GetGameTime`), не стенное;
* такт — событие `net.sync` (один и тот же шаг симуляции у всех); если за первые тики партии оно не приходит
  (одиночная игра) — `game.tick`. Менять: `bot.config{ driver = "auto" | "sync" | "tick" }`;
* случайности — `rng` с зерном партии (`rng.sharedSeed`), перебор — по отсортированным ключам.
Проверено тестом: одно зерно → побайтно один и тот же журнал приказов; другое зерно → другой.

## Доктрины и сложность

Встроенные доктрины: `balanced`, `rusher` (рано и кавалерией), `turtle` (оборона, пушки, поздно), `boomer` (экономика,
потом кулак). Своя — `bot.doctrine("name", { base = "rusher", aggression = 0.9, composition = {…}, build = {…} })`;
полный список полей — шапка `api/76_bot_doctrines.lua`. Можно подменить решение (`decide(bot, ctx)` → `"attack"`…),
добавить дерево поведения (`tree`, тикает после решения, контекст — `bot.ctx`) или хук `onThink`.

Сложность: `easy | normal | hard | insane` (скорость мышления, бюджет приказов, ошибки, зрение, масштаб армии, задержка
атаки) или своя таблица `difficulty = { thinkEvery = 1, orderBudget = 40, … }`.

## Деревья поведения (`bt`)

```lua
local tree = bt.selector {
    bt.sequence {
        bt.cond(function(c) return c.enemyNear end),
        bt.timeout(10, bt.action(function(c) c.attack() return bt.RUNNING end)),   -- идём в бой не дольше 10 с
    },
    bt.cooldown(5, bt.action(function(c) c.patrol() end)),
}
local run = bt.new(tree, myContext)
run:tick()      -- "success" | "failure" | "running"
```
Узлы: `sequence selector memSequence memSelector parallel inverter succeeder failer loop retry untilFail cooldown timeout
wait cond action guard random`. Состояние узлов лежит в контексте, одно дерево обслуживает сколько угодно юнитов.
Отладка: `ctx.trace`, `bt.describe(tree)`, `run:path()`.

## Utility-ИИ (`utility`)

```lua
local best, score, all = utility.choose({
    utility.option("flee",   { utility.consider(function(c) return c.hp end, utility.curve.inverse(0, 100)) }),
    utility.option("shoot",  { utility.consider(function(c) return c.dist end, utility.curve.inverse(0, 60)),
                               utility.consider(function(c) return c.ammo end, utility.curve.step(1)) }),
}, ctx, { current = "shoot", inertia = 0.15 })
```
Кривые: `linear inverse quadratic logistic step constant bell custom`; компенсация числа соображений по Дейву Марку;
`epsilon + rng` — случайный выбор среди почти равных; `utility.explain(all)` — текст для лога.

## Свой мир (`bot.setWorld`)

Бот не зовёт игру напрямую, а работает через `bot.world`: `time, players, resources, objects, produceInfo, produce,
canPlace, build, order, rng, log`. По умолчанию они построены на `players/query/buildings/orders`. Подставив свои, бота можно
вести в другой игре, на симуляторе или в тесте — так устроен `tools/api_test/bot_sim.lua`.

## Проверка

```bash
lua tools/api_test/bot_test.lua      # 214 проверок: bt, utility, роли, матч двух ботов на мини-RTS, оборона, бюджет, драйверы
```
Мини-RTS (`bot_sim.lua`): здания, очереди, добыча, бои, туман-подобное зрение. Бот-против-бота играет 20 минут игрового
времени за секунды; проверяются результаты, а не внутренности: строятся казармы, растёт армия, не нападает раньше срока,
рашер нападает, налёт на базу вызывает `defend`, сбой мира не валит игру (после 5 ошибок подряд бот отключается), один и
тот же ход при одном зерне.

## Чего бот НЕ умеет (честно) и что не проверено в игре

* Не посылает крестьян добывать ресурсы: у `orders` нет приказа gather (в игре работает вручную/автоматически).
* Нет осады стен, морских боёв, способностей, лечения, разведки по карте.
* Строительство: `buildings.build` + подбор места по `canPlace` спиралью вокруг базы — на реальной карте не пробовалось.
* **Не проверено в игре**: что `net.sync` приходит в одиночной партии (иначе работает `game.tick`); правильность
  `query.scan`/`buildings.list` для чужих игроков; имена зданий по префиксу нации (`bar/sta/art/hou/tem/aca`);
  производительность при сотнях юнитов (сканирование O(n) раз в мышление — следите за `.perf`); что приказы бота не
  конфликтуют с обычным ИИ игры у того же игрока.
