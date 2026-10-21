# Cossacks 3 ModHub — индекс проверенных модов / index of reviewed mods

`index.json` — список модов, которые ModHub показывает как **Проверен / Verified**. Для каждой версии здесь
закреплены тег релиза, имя архива и его **sha256**: установка сверяет скачанное с этой суммой и без совпадения
не идёт дальше. Подмена релиза после проверки поэтому не пройдёт.

## Как добавить свой мод (pull request)

1. Соберите релиз: `python tools/hub_publish.py <папка мода>` (в репозитории модлоадера) — он создаст архив
   `<id>-<версия>.zip`, посчитает sha256 и напечатает готовую запись.
2. Создайте на GitHub релиз с тегом `v<версия>` и приложите архив (или используйте шаблон Action
   `tools/hub_templates/release.yml`).
3. Добавьте запись в `index.json` → pull request. Проверка (`validate_index.py`) скачает архив и сверит всё сама.
4. Ревьюер читает код мода: Lua-скрипты работают внутри игры, поэтому «Проверен» значит «кто-то посмотрел».

Формат записи:

```json
{
  "id": "my_mod",
  "name": "My Mod",
  "description": "Что делает мод",
  "author": "you",
  "repo": "owner/repo",
  "tags": ["graphics"],
  "requires": [],
  "versions": [
    { "version": "1.0.0", "tag": "v1.0.0", "asset": "my_mod-1.0.0.zip", "sha256": "…64 hex…", "size": 12345,
      "commit": "…", "modloader": ">=0.2", "game": "2.2.x" }
  ]
}
```

Локально: `python validate_index.py index.json`.

---

`index.json` lists mods that ModHub shows as **Verified**. Every version pins the release tag, asset name and its
**sha256**; the installer checks the download against it and stops on any mismatch. See the steps above.
