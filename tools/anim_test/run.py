"""Проверка анимированных моделей: .glb -> .oss/.aaf -> файлы игры. Игра не нужна (нужен компилятор MSVC;
для проверки content.lua на настоящих файлах — ещё и папка игры).

    python tools/anim_test/run.py [--game "<папка игры>"]

Что делает:
  1. make_glb.py собирает тестовые модели (скелетный человечек, мельница);
  2. стенд model_test (собирается из core/ModelConvert.cpp) конвертирует их;
  3. verify_oss.py независимо пересчитывает позы по правилам glTF и сверяет с записанным (без кода конвертера);
  4. регрессия: статичные модели (GlbToOsm) дают те же хеши, что до появления скелетной конверсии;
  5. проверка проверок: испорченный .oss (перевёрнутый кватернион, вывернутый треугольник) обязан провалиться;
  6. content_test (собирается из core/Content.cpp) гонит examples/mods/anim_model_example по настоящим файлам игры
     и проверяет итоговые списки (actors.lib, units.mat, buildings.objects), .actor, .prop, .aaf.
Без компилятора или без игры соответствующие шаги пропускаются — и об этом сказано прямо.
"""
import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
VCVARS = r"C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars32.bat"
GAME_DEFAULT = r"C:\Program Files (x86)\Steam\steamapps\common\Cossacks 3"

failures = []
skipped = []


def step(title, ok, detail=""):
    print(("ok    " if ok else "FAIL  ") + title + (("  — " + detail) if detail else ""))
    if not ok:
        failures.append(title)


def run(cmd, **kw):
    # Пакетные файлы: cmd /c ломает разбор, когда кавычек больше двух (пути с пробелами) — оборачиваем всю команду
    # ещё в одну пару кавычек. Вывод vcvars/cl/наших стендов — в кодировке консоли (cp866 в русской Windows).
    if cmd and cmd[0] == "cmd":
        line = 'cmd /c "' + " ".join('"%s"' % a for a in cmd[2:]) + '"'
        return subprocess.run(line, capture_output=True, text=True, encoding="cp866", errors="replace", **kw)
    return subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace", **kw)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game", default=GAME_DEFAULT)
    args = ap.parse_args()
    tmp = tempfile.mkdtemp(prefix="anim_test_")
    glb = os.path.join(tmp, "glb")

    r = run([sys.executable, os.path.join(HERE, "make_glb.py"), glb])
    step("тестовые .glb собираются", r.returncode == 0, r.stderr.strip()[-200:])

    if not os.path.isfile(VCVARS):
        skipped.append("нет MSVC (%s): стенды конвертера и content.lua не собраны" % VCVARS)
    else:
        mt = os.path.join(ROOT, "tools", "model_test", "run.bat")
        # --- скелет: юнит и часть здания ---
        for name, part in (("puppet", ""), ("puppet_bl", ""), ("mill", "anim")):
            out = os.path.join(tmp, "out_" + name)
            cmd = ["cmd", "/c", mt, "oss", os.path.join(glb, name + ".glb"), out] + ([part] if part else [])
            r = run(cmd)
            built = os.path.isfile(os.path.join(out, "model.oss"))
            step("%s: GlbToOss отрабатывает" % name, built, (r.stdout + r.stderr).strip()[-300:] if not built else "")
            if not built:
                continue
            v = run([sys.executable, os.path.join(HERE, "verify_oss.py"), os.path.join(glb, name + ".glb"),
                     os.path.join(out, "model.oss"), os.path.join(out, "model.aaf")] + ([part] if part else []))
            tail = v.stdout.strip().splitlines()[-2:] if v.stdout.strip() else [v.stderr.strip()[-200:]]
            step("%s: позы, обход, .aaf совпадают с независимым расчётом по glTF" % name, v.returncode == 0, " | ".join(tail) if v.returncode else tail[-1])

            # --- проверка проверок: испорченный файл обязан провалиться ---
            if name == "puppet":
                oss = open(os.path.join(out, "model.oss"), "rb").read()
                nf, fps, nb, nv, nt, nu = struct.unpack_from("<6i", oss, 0)
                # (а) кватернион последнего клипа — в обратную сторону (знак xyz)
                bad = bytearray(oss)
                frames_at = len(oss) - nf * nb * 28
                fr = 100
                for b in range(nb):
                    off = frames_at + (fr * nb + b) * 28 + 12
                    x, y, z, w = struct.unpack_from("<4f", bad, off)
                    struct.pack_into("<4f", bad, off, -x, -y, -z, w)
                # (б) обход ВСЕХ треугольников развёрнут (знак объёма меняется)
                bad2 = bytearray(oss)
                tri_at = 24 + nv * 12
                for i in range(nt):
                    a, b_, c = struct.unpack_from("<3I", bad2, tri_at + i * 12)
                    struct.pack_into("<3I", bad2, tri_at + i * 12, a, c, b_)
                for label, data in (("перевёрнутый кватернион", bad), ("развёрнутый обход треугольников", bad2)):
                    p = os.path.join(tmp, "tampered.oss")
                    open(p, "wb").write(data)
                    vv = run([sys.executable, os.path.join(HERE, "verify_oss.py"), os.path.join(glb, name + ".glb"), p,
                              os.path.join(out, "model.aaf")])
                    step("проверка ловит испорченное: " + label, vv.returncode != 0,
                         "" if vv.returncode != 0 else "НЕ ПОЙМАНО — проверка бесполезна")

        # --- граница костей: 42 проходит, 43 — понятная ошибка ---
        out42 = os.path.join(tmp, "out_chain42")
        r42 = run(["cmd", "/c", mt, "oss", os.path.join(glb, "chain42.glb"), out42])
        ok42 = os.path.isfile(os.path.join(out42, "model.oss"))
        step("42 кости (предел игры) принимаются", ok42, "" if ok42 else (r42.stdout + r42.stderr).strip()[-200:])
        if ok42:
            v = run([sys.executable, os.path.join(HERE, "verify_oss.py"), os.path.join(glb, "chain42.glb"),
                     os.path.join(out42, "model.oss"), os.path.join(out42, "model.aaf")])
            step("42 кости: позы совпадают с расчётом по glTF (глубокая цепочка, 90 кадров)", v.returncode == 0,
                 "" if v.returncode == 0 else v.stdout.strip()[-200:])
        # 43 и 60 костей: конвертер сам сливает лишние мелкие кости в предков (пальцы -> кисть), а не отказывает
        for n in (43, 60):
            outn = os.path.join(tmp, "out_chain%d" % n)
            rn = run(["cmd", "/c", mt, "oss", os.path.join(glb, "chain%d.glb" % n), outn])
            merged = "%d bones in the .glb, the game allows 42: merged %d" % (n, n - 42) in rn.stdout and ", 42 bones," in rn.stdout
            step("%d костей: лишние сливаются в предков, остаётся 42" % n, merged and os.path.isfile(os.path.join(outn, "model.oss")),
                 "" if merged else rn.stdout.strip()[-260:])
        # Позы после слияния — по независимому эталону: та же цепочка, где 18 последних коробок уже привязаны к кости 41.
        out60 = os.path.join(tmp, "out_chain60")
        vm = run([sys.executable, os.path.join(HERE, "verify_oss.py"), os.path.join(glb, "chain60_ref.glb"),
                  os.path.join(out60, "model.oss"), os.path.join(out60, "model.aaf")])
        step("60 костей после слияния: позы совпадают с расчётом по эталону (42 кости, 18 коробок на последней)",
             vm.returncode == 0, "" if vm.returncode == 0 else vm.stdout.strip()[-260:])
        rp = run(["cmd", "/c", mt, "oss", os.path.join(glb, "parts43.glb"), os.path.join(tmp, "out_parts43")])
        caughtp = "ERROR" in rp.stdout and "42" in rp.stdout and "merge" in rp.stdout
        step("43 жёстких анимированных детали слить нельзя — понятная ошибка", caughtp, "" if caughtp else rp.stdout.strip()[-200:])

        # доктор моделей (tools/modeldoctor.py): его выводы должны совпадать с тем, что делает конвертер
        dc = run([sys.executable, os.path.join(ROOT, "tools", "modeldoctor.py"), os.path.join(glb, "chain60.glb")])
        step("доктор моделей: 60 костей — «сольётся 18», как делает конвертер", "сольётся 18" in dc.stdout and dc.returncode == 0,
             dc.stdout.strip()[-200:] if "сольётся 18" not in dc.stdout else "")
        dp = run([sys.executable, os.path.join(ROOT, "tools", "modeldoctor.py"), os.path.join(glb, "puppet.glb")])
        step("доктор моделей: кукла — 7 костей в пределе, все четыре клипа найдены", "7 ≤ 42" in dp.stdout and "клип «death»" in dp.stdout and dp.returncode == 0,
             dp.stdout.strip()[-200:])
        dn = run([sys.executable, os.path.join(ROOT, "tools", "modeldoctor.py"), os.path.join(HERE, "run.py")])
        step("доктор моделей: не-.glb отклоняется понятной ошибкой", dn.returncode == 2 and "это не .glb" in dn.stdout, dn.stdout.strip()[-120:])

        # --- регрессия статичных моделей ---
        base = {}
        for line in open(os.path.join(HERE, "baseline_osm.txt"), encoding="utf-8"):
            if line.startswith("#") or not line.strip():
                continue
            base[line.strip()] = True
        got = []
        for src, prefix in ((os.path.join(ROOT, "examples", "mods", "model_example", "models", "box.glb"), ""),
                            (os.path.join(glb, "puppet.glb"), "puppet.glb "), (os.path.join(glb, "mill.glb"), "mill.glb ")):
            r = run(["cmd", "/c", mt, "osm", src, os.path.join(tmp, "osm_" + os.path.basename(src))])
            for line in r.stdout.splitlines():
                if line.startswith("part '") or line.startswith("texture:"):
                    got.append(prefix + line.strip())
        # у box.glb и мельницы часть "anim" — новая, в базовой линии её нет: сравниваем только то, что в ней есть
        missing = [b for b in base if b not in got]
        step("GlbToOsm: статичные модели дают прежние хеши (%d проверено)" % len(base), not missing, "; ".join(missing[:2]))

        # --- content.lua на настоящих файлах ---
        game = args.game
        if not os.path.isdir(os.path.join(game, "data", "actors")):
            skipped.append("нет папки игры (%s): content.lua на настоящих файлах не проверен, --game" % game)
        else:
            cout = os.path.join(tmp, "content")
            mod = os.path.join(ROOT, "examples", "mods", "anim_model_example")
            r = run(["cmd", "/c", os.path.join(ROOT, "tools", "content_test", "run.bat"), game, cout, mod])
            log = r.stdout
            errors = [l for l in log.splitlines() if l.startswith("[ERROR]")]
            step("content.lua: пример собирается без ошибок", not errors and "=== " in log, "; ".join(errors[:2]))
            check_content(cout, game)

    print()
    for s in skipped:
        print("ПРОПУЩЕНО: " + s)
    shutil.rmtree(tmp, ignore_errors=True)
    if failures:
        print("\nПРОВАЛЕНО: %d" % len(failures))
        sys.exit(1)
    print("\nвсе проверки анимации пройдены" + (" (кроме пропущенных)" if skipped else ""))


def read(p):
    return open(p, encoding="utf-8", errors="replace").read() if os.path.isfile(p) else ""


def check_content(cout, game):
    f = lambda k: os.path.join(cout, "files", k.replace("\\", os.sep))
    pt = lambda k: os.path.join(cout, "patched", k.replace("\\", os.sep))
    for key in ("data/actors/units/mlpuppet.oss", "data/actors/units/mlpuppet.actor", "data/animations/aaf/mlpuppet.aaf",
                "data/materials/units/mlpuppet.dds", "data/objects/units/mlpuppet.prop",
                "data/actors/buildings/commoneur/attach/eurmilanim.oss", "data/animations/aaf/eurmilanim.aaf",
                "data/actors/buildings/ukr/attach/ukrcenanim.oss", "data/actors/buildings/ukr/attach/ukrcenanim.actor",
                "data/objects/buildings/attach/ukrcenanim.prop"):
        step("создан файл " + key, os.path.isfile(f(key)) and os.path.getsize(f(key)) > 0)
    libs = read(pt("data/actors/actors.lib"))
    step("actors.lib: запись юнита и новой анимированной части здания",
         "LODActorName = mlpuppet" in libs and "LODActorName = ukrcenanim" in libs)
    # разделы должны быть уравновешены: у каждого section.begin есть section.end
    step("actors.lib: section.begin/end сбалансированы", len(re.findall(r"section\.begin", libs)) == len(re.findall(r"section\.end", libs)),
         "%d/%d" % (len(re.findall(r"section\.begin", libs)), len(re.findall(r"section\.end", libs))))
    mat = read(pt("data/materials/units/units.mat"))
    step("units.mat: материал юнита", "Material.Name = mlpuppet" in mat and "units\\mlpuppet.dds" in mat)
    objs = read(pt("data/objects/buildings/buildings.objects"))
    step("buildings.objects: новая часть здания", "attach\\ukrcenanim.prop" in objs)
    # логика: имена клипов игры родителя все есть в .aaf юнита
    # родитель юнита — как написано в content.lua примера (раньше был зашит musketeer18)
    example = read(os.path.join(ROOT, "examples", "mods", "anim_model_example", "content.lua"))
    parent_sid = re.search(r'sid = "mlpuppet", from = "(\w+)"', example).group(1)
    parent = read(os.path.join(game, "data", "animations", "aaf", parent_sid + ".aaf"))
    need = re.findall(r'"([^"]+)"', parent)
    have = re.findall(r'"([^"]+)"', read(f("data/animations/aaf/mlpuppet.aaf")))
    lack = [n for n in need if n not in have]
    step("аниматор: все клипы, которых ждёт логика родителя (%s), есть в .aaf юнита" % parent_sid, not lack, ("нет: " + ", ".join(lack)) if lack else "")
    actor = read(f("data/actors/units/mlpuppet.actor"))
    step(".actor юнита ссылается на свои .oss и .aaf",
         "mlpuppet.oss" in actor and "mlpuppet.aaf" in actor and "ShaderID" in actor)
    prop = read(f("data/objects/units/mlpuppet.prop"))
    step(".prop юнита: свои актёр и материал, логика (acl) родителя",
         "LODActorName = mlpuppet" in prop and "DefaultMaterialName = mlpuppet" in prop and "FrameAnimationCyclesLibName = " + parent_sid in prop)


if __name__ == "__main__":
    main()
