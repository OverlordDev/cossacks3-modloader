# Cossacks 3 Modloader — 4 мини-мода за 5 минут

Каждый мод — папка в `modloader/mods/`. Внутри `manifest.lua` (кто это) плюс код: Lua или описание в `content.lua`.
Включить мод: в `modloader/modstate.txt` строка `имя_мода=1` (или в игровом меню модов). Lua-моды подхватываются
командой `.lua reload` в консоли, `content.lua` и модели — после перезапуска игры.

---

## 1. Стальные мушкетёры — характеристики юнита (`shared.lua`, 3 строки)
```lua
events.on("game.start", function()
    balance.setHP("musketeer18", 2000)        -- здоровье
    balance.setDamage("musketeer18", 300, 1)  -- урон выстрела
    balance.setSpeed("musketeer18", 2)        -- скорость x2
end)
```
Мод `shared` работает у всех игроков одинаково, поэтому в сетевой игре нет рассинхрона.

## 2. Авиаудар по F6 — событие, курсор, сеть, способность
`client.lua`:
```lua
input.bind("F6", function()
    local x, _, z = native.GetCurrentMouseWorldCoord()  -- точка под курсором
    if x then net.send("airstrike.request", { x = x, z = z }) end
end)
```
`server.lua`:
```lua
abilities.define("airstrike", { cooldown = 6, damage = 600, radius = 14, effect = "howitzer" })

net.on("airstrike.request", function(data, from)
    abilities.fire("airstrike", data.x, data.z, { owner = game.playerIndexOf(from) })
end)
```
Клиент просит, хост проверяет и применяет. Так устроены все мультиплеерные моды.

## 3. Новая нация и новый юнит — без единой строки логики (`content.lua`)
```lua
nation { sid = "zap", from = "ukr",
         name = { ru = "Запорожская Сечь", en = "Zaporozhian Sich" } }

unit { sid = "hetmguard", from = "serdiuk", nations = { "ukr", "zap" },
       base = { maxhp = 200, speed = 0.67, ["weapon[1].damageinit"] = 40, ["weapon[1].damage"] = 40 },
       name = { ru = "Гетманский страж", en = "Hetman's Guard" } }
```
Нация — копия шаблона (здания, юниты, ИИ). Юнит — копия родителя с вашими правками.

## 4. Своя модель из Blender (`content.lua`, 4 строки)
```lua
model { file = "models/mine.glb",
        osm  = "data/actors/buildings/commoneur/eurcoa.osm" }   -- какое здание заменяем
```
Blender: File → Export → glTF 2.0 → **glTF Binary (.glb)**. Меш, текстура и материалы конвертируются сами; родные
стадии стройки, руины и вращающиеся колёса шахты гасятся автоматически (чего нет в `.glb`, того в игре не будет).

---

## Свой мод за минуту
1. Папка `modloader/mods/my_mod/` и в ней `manifest.lua`:
```lua
return { id = "my_mod", name = "My Mod", version = "1.0.0", author = "you",
         shared = "shared.lua", multiplayer = "required", enabled = true }
```
2. `shared.lua` с любым кодом из примеров выше.
3. Игра → консоль → `.lua reload`. Ошибки и `log.info(...)` — в `modloader/modloader.log`.

Справка: `MODDING.md` (как делать моды), `AI_MODDING_REFERENCE.md` (все функции API), в консоли `.find <слово>` — поиск
по 4856 нативам игры. Инспектор объектов и редактор мира на CEF — во встроенных инструментах модлоадера.
