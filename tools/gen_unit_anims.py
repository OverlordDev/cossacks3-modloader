#!/usr/bin/env python3
"""Список обязательных анимаций каждого юнита игры -> UNIT_ANIMATIONS.md.

    python tools/gen_unit_anims.py ["<папка игры>"]

Цепочка, как её читает модлоадер (core/Content.cpp): data/objects/units/<юнит>.prop -> LODActorName -> data/actors/actors.lib ->
файл .actor -> Animations.LoadFromFile -> .aaf со списком клипов. Модлоадер требует от юнита с `from = "<родитель>"` ровно эти
имена (недостающие достраивает, см. CHARACTERS.md).
"""
import collections
import glob
import os
import re
import sys

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GAME = sys.argv[1] if len(sys.argv) > 1 else r"C:\Program Files (x86)\Steam\steamapps\common\Cossacks 3"


def read(p):
    return open(p, encoding="latin-1").read()


def value(text, key):
    m = re.search(r"^\s*" + re.escape(key) + r"\s*=\s*(.+?)\s*$", text, re.M)
    return m.group(1) if m else ""


def aaf_names(path):
    lines = read(path).split("\n")
    return [re.match(r'\s*"([^"]*)"', l).group(1) for l in lines[2:2 + int(lines[1])] if re.match(r'\s*"([^"]*)"', l)]


def main():
    data = os.path.join(GAME, "data")
    actors = {}
    for m in re.finditer(r"LODActorName\s*=\s*(\S+)\s*\n\s*LODActorFileName\s*=\s*(\S+)", read(os.path.join(data, "actors", "actors.lib"))):
        actors[m.group(1).lower()] = m.group(2)
    units = {}
    for prop in sorted(glob.glob(os.path.join(data, "objects", "units", "*.prop"))):
        sid = os.path.basename(prop)[:-5]
        actor = actors.get(value(read(prop), "LODActorName").lower())
        if not actor:
            continue
        actor_path = os.path.join(GAME, actor.lstrip(".\\/").replace("\\", os.sep))
        if not os.path.isfile(actor_path):
            continue
        aaf = value(read(actor_path), "Animations.LoadFromFile")
        aaf_path = os.path.join(GAME, aaf.lstrip(".\\/").replace("\\", os.sep)) if aaf else ""
        if aaf_path and os.path.isfile(aaf_path):
            units[sid] = (os.path.basename(aaf_path)[:-4], aaf_names(aaf_path))
    groups = collections.defaultdict(list)
    for sid, (aaf, names) in units.items():
        groups[tuple(names)].append(sid)

    out = ["# Обязательные анимации юнитов", "",
           "Список клипов, которые ждёт логика юнита игры. Если у вашего юнита `from = \"<родитель>\"`, модлоадер требует от него ровно",
           "этот набор имён: чего нет в вашей модели, он достраивает (правила — `CHARACTERS.md`, «Что делает модлоадер с вашими клипами»);",
           "что вы дали сами, идёт как есть. Минимум для своей модели — четыре клипа: `walk`, `idle`, `attack`, `death`.", "",
           "Файл создан скриптом `python tools/gen_unit_anims.py` по файлам игры (юнитов: %d, разных наборов клипов: %d)." % (len(units), len(groups)), "",
           "Как читать имена: `walk*` — ходьба, `idle*` — стойка, `attack*` — удар/выстрел (`before`/`after` — первая и вторая часть удара),",
           "`death*` — смерть, `prepare*`/`unprepare*`/`trans*` — переходы между состояниями. Что именно делает каждый переход в бою, игра не",
           "документирует: значение выведено по именам. Для таких имён модлоадер берёт кадры стойки.", "",
           "## Наборы клипов", "",
           "Юниты с одинаковым списком сгруппированы. Номер набора — только для навигации.", ""]
    ordered = sorted(groups.items(), key=lambda kv: (-len(kv[1]), kv[0]))
    for i, (names, sids) in enumerate(ordered, 1):
        out.append("### Набор %d — %d юнит(ов), клипов: %d" % (i, len(sids), len(names)))
        out.append("")
        out.append("Клипы: " + ", ".join("`%s`" % n for n in names))
        out.append("")
        out.append("Юниты: " + ", ".join("`%s`" % s for s in sorted(sids)))
        out.append("")
    out += ["## По юнитам (родитель -> .aaf)", "", "| Юнит (`from`) | Файл анимаций | Клипов | Набор |", "|---|---|---|---|"]
    index = {names: i for i, (names, _s) in enumerate(ordered, 1)}
    for sid in sorted(units):
        aaf, names = units[sid]
        out.append("| `%s` | `%s.aaf` | %d | %d |" % (sid, aaf, len(names), index[tuple(names)]))
    out.append("")
    path = os.path.join(ROOT, "UNIT_ANIMATIONS.md")
    open(path, "w", encoding="utf-8", newline="\n").write("\n".join(out))
    print("записано %s: юнитов %d, наборов %d" % (path, len(units), len(groups)))


main()
