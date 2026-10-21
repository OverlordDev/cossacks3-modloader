#!/usr/bin/env python3
"""Свой персонаж с анимациями одной командой: из .glb получается готовая папка мода.

    python tools/newunit.py hero.glb                              # рядом, в ./hero
    python tools/newunit.py hero.glb --id my_hero --name "Мой герой"
    python tools/newunit.py hero.glb --out "C:\\...\\Cossacks 3\\modloader\\mods"
    python tools/newunit.py hero.glb --anim walk=Walking.glb --anim idle=Idle.glb --anim attack=Slash.glb --anim death=Dying.glb

Что делает: смотрит модель (рост, клипы, кости), подбирает `scale` под рост родных юнитов (~2.2 м), раскладывает файлы
(models/…glb) и пишет manifest.lua и content.lua с пояснениями к каждому полю — рабочие, их можно сразу запускать.
Анимации из отдельных файлов (Mixamo: персонаж отдельно, каждая анимация своим .glb) — ключи --anim роль=файл.
Подробно, с примерами и «симптом — причина — что делать»: CHARACTERS.md.

Код возврата: 0 — папка создана, 1 — модель отклонена или заготовка не прошла проверку, 2 — не удалось прочитать файл.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import modeldoctor as md  # noqa: E402  (тот же разбор .glb и те же правила ролей, что у доктора и конвертера)

HUMAN_HEIGHT = 2.2  # родной пехотинец игры ~2.0–2.3 м (MODEL_FORMATS.md)


def measure(path):
    """Рост модели и список анимаций — теми же чтецами, что у доктора. Возвращает словарь или бросает ValueError."""
    js, blob = md.load_glb(path)
    lo, hi = [1e9] * 3, [-1e9] * 3
    for mesh in js.get("meshes", []):
        for prim in mesh.get("primitives", []):
            if prim.get("mode", 4) != 4:
                continue
            pts, _acc = md.read_accessor(js, blob, prim["attributes"]["POSITION"])
            for p in pts:
                for k in range(3):
                    lo[k], hi[k] = min(lo[k], p[k]), max(hi[k], p[k])
    if lo[0] > hi[0]:
        raise ValueError("в файле нет треугольных мешей")
    size = [hi[k] - lo[k] for k in range(3)]
    raws = [md.clip_raw(a.get("name") or "clip%d" % i) for i, a in enumerate(js.get("animations", []))]
    return {"height": size[1], "width": size[0], "depth": size[2], "clips": raws, "skins": len(js.get("skins", []))}


def pick_scale(height):
    """1.0, если рост уже как у родных юнитов (1.9–2.6 м), иначе множитель до ~2.2 м (округлён до тысячных)."""
    if 1.9 <= height <= 2.6 or height <= 1e-6:
        return 1.0
    return float("%.3g" % (HUMAN_HEIGHT / height))


def lua_str(text):
    return '"' + text.replace("\\", "\\\\").replace('"', '\\"') + '"'


def sanitize_id(text):
    out = re.sub(r"[^a-z0-9_]+", "_", text.lower()).strip("_")
    return out or "my_character"


MANIFEST = '''-- Паспорт мода.
return {{
    id = {id},
    name = {name},
    version = "0.1.0",
    author = "",
    description = {desc},
    enabled = true,
    -- Новый тип юнита: у всех игроков партии мод должен быть один и тот же ("required"). Если мод только красит
    -- уже существующий тип — можно "optional", но здесь юнит новый.
    multiplayer = "required",
}}
'''

CONTENT = '''-- {title}: свой персонаж с анимациями из {glb}.
-- Подробно, с примерами и таблицей «симптом — причина — что делать»: CHARACTERS.md в папке модлоадера.
--
-- Запомнить:
--   * Нужен ПЕРЕЗАПУСК игры: модель конвертируется при старте.
--   * Что именно сделал конвертер (какой клип стал ходьбой, убрано ли движение вперёд, строится ли падение при смерти) —
--     в modloader/modloader.log, строки «[content] ...».
--   * Проверить модель до игры: python tools/modeldoctor.py {glb}
unit {{
    -- Внутреннее имя типа: латиница и цифры; не должно совпадать с юнитами игры.
    sid = {sid},
    -- На кого похож по логике (стрельба, найм, цена). Вид и движения — свои.
    from = {parent},
    -- Кто нанимает (нужны здания этой нации; для другой нации — другой родитель).
    nations = {{ {nations} }},
    -- Клетка в панели найма (колонка, строка); рядом с родителем, если не занято.
    cell = {{ 1, 1 }},
    name = {{ ru = {name}, en = {name} }},
    model = {{
        file = {glb_rel},
        -- Размер: 1 = как в файле (метры Blender), у родных юнитов рост ~2.2 м.
        scale = {scale},{scale_note}
        -- true: альфа PNG-текстуры = маска цвета игрока (255 красить, 0 нет).
        playercolor = false,
        -- Юнит смотрит боком или задом? Поворот вокруг вертикали в градусах: 90, -90 или 180.
        -- rotate = 90,
{clips}{animations}
        -- По умолчанию ходьба с движением вперёд в анимации «ставится на месте» (юнита двигает игра):
        -- in_place = false,
        -- По умолчанию, если нет анимации смерти, юнит падает назад:
        -- fall_death = false,
        -- По умолчанию роль клипа угадывается по имени (Run -> walk, Idle -> idle, Slash -> attack...):
        -- guess_clips = false,
    }},
}}
'''


def build(args):
    glb_src = os.path.abspath(args.glb)
    try:
        info = measure(glb_src)
    except (OSError, ValueError) as e:
        print("не удалось прочитать модель: %s" % e)
        return 2
    stem = os.path.splitext(os.path.basename(glb_src))[0]
    mod_id = sanitize_id(args.id or stem)
    # Имя типа не должно совпасть с юнитами игры (archer, pikeman...): без явного --sid добавляем приставку ml, как у примеров.
    sid = sanitize_id(args.sid).replace("_", "")[:24] if args.sid else "ml" + mod_id.replace("_", "")[:22]
    if not re.fullmatch(r"[a-z][a-z0-9]*", sid or ""):
        sid = "ml" + (sid or "char")
    name = args.name or mod_id.replace("_", " ").title()
    out_dir = os.path.join(os.path.abspath(args.out or "."), mod_id)
    if os.path.exists(out_dir) and os.listdir(out_dir):
        print("папка %s уже есть и не пуста — выберите другой --id или --out" % out_dir)
        return 1

    extra = []  # (роль, путь к файлу)
    for a in args.anim or []:
        role, _, path = a.partition("=")
        role, path = role.strip().lower(), path.strip().strip('"')
        if not role or not path or not os.path.isfile(path):
            print("--anim роль=файл.glb: файл «%s» не найден (%s)" % (path, a))
            return 2
        extra.append((role, os.path.abspath(path)))

    os.makedirs(os.path.join(out_dir, "models"))
    glb_name = os.path.basename(glb_src)
    shutil.copyfile(glb_src, os.path.join(out_dir, "models", glb_name))
    anim_lines = []
    for role, path in extra:
        base = os.path.basename(path)
        if os.path.abspath(path) != glb_src:
            shutil.copyfile(path, os.path.join(out_dir, "models", base))
        anim_lines.append("            %s = %s," % (role, lua_str("models/" + base)))

    scale = pick_scale(info["height"])
    scale_note = ""
    if scale != 1.0:
        scale_note = "  -- рост в файле %.2f м, у родных юнитов ~2.2 м: %.3g даёт ~%.1f м" % (info["height"], scale, info["height"] * scale)
    else:
        scale_note = "  -- рост %.2f м — как у родных юнитов (~2.0–2.3 м), множитель не нужен" % info["height"]

    guessed = md.assign_roles(info["clips"])
    covered = {md.clip_name(r) for r in info["clips"]} | set(guessed.values())
    lines = ["        -- Клипы файла: " + (", ".join("«%s»" % c for c in info["clips"]) if info["clips"] else "нет (юнит будет в одной позе)") + ".",
             "        -- Роль клипа (walk/idle/attack/death) берётся из имени; если угадано не то — назначьте сами:"]
    sample = info["clips"][0] if info["clips"] else "Имя анимации"
    lines.append("        -- clips = { walk = %s },   -- имя анимации из файла (регистр не важен, достаточно части имени)" % lua_str(sample))
    for i, role in sorted(guessed.items()):
        lines.append("        --   «%s» будет использован как %s (угадано по имени)" % (info["clips"][i], role))
    missing = [r for r in ("walk", "idle", "attack", "death") if not any(n.startswith(r) for n in covered)
               and not any(role == r for role, _p in extra)]
    for r in missing:
        lines.append("        --   нет клипа «%s»: %s" % (r, {
            "walk": "юнит будет скользить в стойке — добавьте ходьбу (имя Walk/Run или animations = { walk = ... })",
            "idle": "возьмётся первый клип файла",
            "attack": "при ударе/выстреле юнит будет стоять",
            "death": "будет построено падение назад"}[r]))
    clips_text = "\n".join(lines) + "\n"
    if anim_lines:
        anim_text = ("        -- Анимации из отдельных файлов (на ТОМ ЖЕ скелете, что персонаж): роль = файл.\n"
                     "        animations = {\n" + "\n".join(anim_lines) + "\n        },\n")
    else:
        anim_text = ("        -- Анимации отдельными файлами (Mixamo: персонаж отдельно, каждая анимация своим .glb на ТОМ ЖЕ скелете):\n"
                     "        -- animations = { walk = \"models/walk.glb\", idle = \"models/idle.glb\", attack = \"models/slash.glb\", death = \"models/die.glb\" },\n")

    nations = ", ".join(lua_str(n) for n in (args.nation or ["ukr"]))
    with open(os.path.join(out_dir, "content.lua"), "w", encoding="utf-8", newline="\n") as f:
        f.write(CONTENT.format(name=lua_str(name), title=name, glb=glb_name, glb_rel=lua_str("models/" + glb_name), sid=lua_str(sid),
                               parent=lua_str(args.parent), nations=nations, scale=("%g" % scale), scale_note=scale_note,
                               clips=clips_text, animations=anim_text))
    with open(os.path.join(out_dir, "manifest.lua"), "w", encoding="utf-8", newline="\n") as f:
        f.write(MANIFEST.format(name=lua_str(name), id=lua_str(mod_id), desc=lua_str("Персонаж «%s» (модель и анимации из .glb). Нужен перезапуск игры." % name)))

    print("Готово: %s" % out_dir)
    print("  модель: рост %.2f м, клипов %d, скинов %d; scale = %g" % (info["height"], len(info["clips"]), info["skins"], scale))
    for i, role in sorted(guessed.items()):
        print("  клип «%s» станет «%s» (угадано по имени)" % (info["clips"][i], role))
    for r in missing:
        print("  нет клипа «%s» — см. пояснение в content.lua" % r)

    # Проверка заготовки: тем же modcheck, что и любой мод, и доктором модели — как для всякого мода.
    ok = True
    r = subprocess.run([sys.executable, os.path.join(HERE, "modcheck.py"), out_dir], capture_output=True, text=True, encoding="utf-8", errors="replace")
    print("\nmodcheck: " + (r.stdout.strip().splitlines()[-1] if r.stdout.strip() else r.stderr.strip()[-200:]))
    if r.returncode != 0:
        ok = False
    d = subprocess.run([sys.executable, os.path.join(HERE, "modeldoctor.py"), glb_src], capture_output=True, text=True, encoding="utf-8", errors="replace")
    verdict = [l for l in d.stdout.splitlines() if "✖" in l]
    for l in verdict:
        print("доктор моделей: " + l.strip())
    if d.returncode == 1:
        ok = False
    print("\nДальше:")
    print("  1. Папку %s положите в <игра>\\modloader\\mods (или запустите с --out на эту папку)." % mod_id)
    print("  2. Запустите игру через лаунчер, в меню модов (Insert) убедитесь, что мод включён.")
    print("  3. Юнит нанимается в казарме выбранной нации; что сделал конвертер — в modloader\\modloader.log.")
    print("  4. Выглядит не так (боком, мелкий, не двигается)? CHARACTERS.md, раздел «Симптом — причина — что делать».")
    return 0 if ok else 1


def main():
    ap = argparse.ArgumentParser(description="Заготовка мода со своим персонажем из .glb")
    ap.add_argument("glb", help="модель персонажа (glTF Binary, .glb)")
    ap.add_argument("--id", help="id мода и имя папки (латиница, цифры, _); по умолчанию — имя файла")
    ap.add_argument("--sid", help="внутреннее имя типа юнита (латиница, цифры); по умолчанию — id без «_»")
    ap.add_argument("--name", help="название юнита в игре")
    ap.add_argument("--parent", default="serdiuk", help="юнит-родитель (логика, стрельба, цена); по умолчанию serdiuk (Украина)")
    ap.add_argument("--nation", action="append", help="нация, которая нанимает (трёхбуквенный код, можно несколько); по умолчанию ukr")
    ap.add_argument("--anim", action="append", help="анимация из отдельного файла: роль=файл.glb (walk=Walking.glb)")
    ap.add_argument("--out", help="куда положить папку мода (по умолчанию текущая); сюда же подойдёт <игра>\\modloader\\mods")
    sys.exit(build(ap.parse_args()))


if __name__ == "__main__":
    main()
