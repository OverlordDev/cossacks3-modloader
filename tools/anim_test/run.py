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


def osm_rotated(base_path, turned_path, degrees):
    """Независимо читает два .osm (tools/formats/c3models.py) и проверяет, что вершины второго — первые, повёрнутые вокруг
    вертикали на degrees (против часовой сверху); Z, треугольники и UV те же. Возвращает (ok, причина)."""
    sys.path.insert(0, os.path.join(ROOT, "tools", "formats"))
    import c3models
    import math
    try:
        a, b = c3models.read_osm(base_path), c3models.read_osm(turned_path)
    except (OSError, ValueError) as e:
        return False, "не прочитан .osm: %s" % e
    va, vb = a["frames"][0][1], b["frames"][0][1]
    if len(va) != len(vb) or a["tris"] != b["tris"] or a["uv"] != b["uv"]:
        return False, "число вершин, треугольники или UV изменились"
    c, s = math.cos(math.radians(degrees)), math.sin(math.radians(degrees))
    worst = 0.0
    for (x, y, z, _), (x2, y2, z2, _) in zip(va, vb):
        worst = max(worst, abs(c * x - s * y - x2), abs(s * x + c * y - y2), abs(z - z2))
    return worst < 1e-4, "" if worst < 1e-4 else "наибольшее расхождение %.4f" % worst


def clip_frames(oss_path, aaf_path):
    """{имя клипа: [запись каждого кадра: tx ty tz qx qy qz qw у всех костей, подряд]} — независимым чтением (c3models)."""
    import c3models
    m = c3models.read_oss(oss_path)
    out = {}
    for name, first, last, _kind in c3models.read_aaf(aaf_path):
        out[name] = [[x for bone in m["frames"][f] for x in bone] for f in range(first, last + 1)]
    return out


def clips_diff(a, b):
    """Наибольшее расхождение двух списков кадров (по модулю знака кватерниона: q и -q — один поворот)."""
    if len(a) != len(b):
        return 1e9
    worst = 0.0
    for fa, fb in zip(a, b):
        for k in range(0, len(fa), 7):
            qa, qb = fa[k + 3:k + 7], fb[k + 3:k + 7]
            sign = -1.0 if sum(x * y for x, y in zip(qa, qb)) < 0 else 1.0
            worst = max(worst, max(abs(x - y) for x, y in zip(fa[k:k + 3], fb[k:k + 3])),
                        max(abs(x - sign * y) for x, y in zip(qa, qb)))
    return worst


def skinned(oss_path, frame):
    """Вершины юнита в кадре по формуле игры p' = R(q)ᵀ·p + t (одна кость на вершину) — независимо от конвертера."""
    import c3models
    import numpy as np
    m = c3models.read_oss(oss_path)
    pos = np.array(m["pos"])
    out = np.zeros_like(pos)
    for i, ws in enumerate(m["weights"]):
        b = max(ws, key=lambda bw: bw[1])[0]
        fr = m["frames"][frame][b]
        x, y, z, w = fr[3:]
        R = np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                      [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                      [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])
        out[i] = R.T @ pos[i] + np.array(fr[:3])
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game", default=GAME_DEFAULT)
    args = ap.parse_args()
    tmp = tempfile.mkdtemp(prefix="anim_test_")
    glb = os.path.join(tmp, "glb")

    r = run([sys.executable, os.path.join(HERE, "make_glb.py"), glb])
    step("тестовые .glb собираются", r.returncode == 0, r.stderr.strip()[-200:])

    # --- раскладка кадров .oss: по родным файлам игры, а не по нашему же коду (иначе ошибка в раскладке сидит и в
    #     конвертере, и в читалке, и проверка зелёная — так и было: кадры писались «по кадрам», игра читает «по костям») ---
    sys.path.insert(0, os.path.join(ROOT, "tools", "formats"))
    import c3models
    units_dir = os.path.join(args.game, "data", "actors", "units")
    if not os.path.isdir(units_dir):
        skipped.append("нет папки игры (%s): раскладка кадров .oss по родным файлам не проверена, --game" % args.game)
    else:
        multi = by_bone = by_frame = 0
        for name in sorted(os.listdir(units_dir)):
            if not name.endswith(".oss"):
                continue
            p = os.path.join(units_dir, name)
            nb = struct.unpack_from("<i", open(p, "rb").read(12), 8)[0]
            if nb < 2:
                continue  # у модели с одной костью обе раскладки совпадают
            bm, fm = c3models.frame0_identity(p)
            multi += 1
            by_bone += bm
            by_frame += fm
        step("раскладка кадров .oss — ПО КОСТЯМ: у родных моделей кадр 0 единичен у всех костей (%d из %d; «по кадрам» — только %d)"
             % (by_bone, multi, by_frame), multi > 20 and by_bone == multi and by_frame < multi)

    if not os.path.isfile(VCVARS):
        skipped.append("нет MSVC (%s): стенды конвертера и content.lua не собраны" % VCVARS)
    else:
        mt = os.path.join(ROOT, "tools", "model_test", "run.bat")
        # --- скелет: юнит и часть здания ---
        for name, part in (("puppet", ""), ("puppet_bl", ""), ("mill", "anim"), ("walker", "")):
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

            if name == "puppet":
                bm, fm = c3models.frame0_identity(os.path.join(out, "model.oss"))
                step("puppet: наш .oss записан по костям, как у родных (кадр 0 единичен при чтении «кость × кадр», при «кадр × кость» нет)",
                     bm and not fm, "" if bm and not fm else "по костям %s, по кадрам %s" % (bm, fm))

            if name == "walker":
                # Время клипов. Цикл без замыкающего ключа (Blender: кадры 1..32 при 24 к/с, первый ключ в 1/24, а не в 0)
                # должен получиться ровно по периоду — 40 кадров при 30 к/с, без повторных кадров на стыке; одноразовый
                # клип (attack) — от первого ключа до последнего: 10 ключей = 0.375 с -> 13 кадров.
                aaf = open(os.path.join(out, "model.aaf"), encoding="latin-1").read()
                got = {m_.group(1): (int(m_.group(2)), int(m_.group(3)))
                       for m_ in re.finditer(r'"(\w+)",(\d+),(\d+),morph', aaf)}
                want = {"walk": (1, 40), "idle": (41, 70), "attack": (71, 83)}
                step("walker: клипы по правилам времени (walk 40 кадров по периоду, idle 30, attack одноразовый 13)",
                     got == want, "" if got == want else "получилось %s, ждали %s" % (got, want))
                # проверка проверок: старая раскладка времени (от 0, по длительности, +1 кадр) обязана провалиться
                bad_aaf = os.path.join(tmp, "walker_old_times.aaf")
                open(bad_aaf, "w", encoding="latin-1").write(
                    "AAF\n3\n\"walk\",1,41,morph\n\"idle\",42,71,morph\n\"attack\",72,84,morph\n")
                vb = run([sys.executable, os.path.join(HERE, "verify_oss.py"), os.path.join(glb, name + ".glb"),
                          os.path.join(out, "model.oss"), bad_aaf])
                step("проверка ловит испорченное: клип с лишним кадром на стыке цикла", vb.returncode != 0,
                     "" if vb.returncode != 0 else "НЕ ПОЙМАНО — проверка бесполезна")

            # --- проверка проверок: испорченный файл обязан провалиться ---
            if name == "puppet":
                oss = open(os.path.join(out, "model.oss"), "rb").read()
                nf, fps, nb, nv, nt, nu = struct.unpack_from("<6i", oss, 0)
                # (а) кватернион последнего клипа — в обратную сторону (знак xyz)
                bad = bytearray(oss)
                frames_at = len(oss) - nf * nb * 28
                fr = 100
                for b in range(nb):
                    off = frames_at + (b * nf + fr) * 28 + 12  # кадры лежат по костям: кость * n_frames + кадр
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

        # --- поворот модели (rotate / SetYaw): вершины и кадры поворачиваются одной матрицей ---
        outy = os.path.join(tmp, "out_yaw")
        run(["cmd", "/c", mt, "oss", os.path.join(glb, "puppet.glb"), outy, "--yaw", "-90"])
        vy = run([sys.executable, os.path.join(HERE, "verify_oss.py"), os.path.join(glb, "puppet.glb"),
                  os.path.join(outy, "model.oss"), os.path.join(outy, "model.aaf"), "--yaw", "-90"])
        step("rotate = -90: позы после поворота совпадают с расчётом по glTF (вершины и все кадры)", vy.returncode == 0,
             "" if vy.returncode == 0 else vy.stdout.strip()[-200:])
        vn = run([sys.executable, os.path.join(HERE, "verify_oss.py"), os.path.join(glb, "puppet.glb"),
                  os.path.join(outy, "model.oss"), os.path.join(outy, "model.aaf")])
        step("проверка поворота не пустая: без --yaw расчёт расходится с повёрнутой моделью", vn.returncode != 0,
             "" if vn.returncode != 0 else "НЕ ПОЙМАНО — проверка бесполезна")

        # --- поворот статичной модели (GlbToOsm): вершины поворачиваются на тот же угол, остальное не меняется ---
        box = os.path.join(ROOT, "examples", "mods", "model_example", "models", "box.glb")
        o0, o90 = os.path.join(tmp, "osm_yaw0"), os.path.join(tmp, "osm_yaw90")
        run(["cmd", "/c", mt, "osm", box, o0])
        run(["cmd", "/c", mt, "osm", box, o90, "--yaw", "90"])
        ok, why = osm_rotated(os.path.join(o0, "main.osm"), os.path.join(o90, "main.osm"), 90)
        step("rotate = 90 у статичной модели: каждая вершина повёрнута на 90° вокруг вертикали, высота и UV те же", ok, why)
        ok0, _ = osm_rotated(os.path.join(o0, "main.osm"), os.path.join(o0, "main.osm"), 90)
        step("проверка поворота .osm не пустая: неповёрнутую модель она не принимает за повёрнутую", not ok0,
             "" if not ok0 else "НЕ ПОЙМАНО — проверка бесполезна")

        # --- доктор моделей и канал Scale: ругается на настоящий сквош, не на вечные 1,1,1 ---
        df = run([sys.executable, os.path.join(ROOT, "tools", "modeldoctor.py"), os.path.join(glb, "scale_flat.glb")])
        ds = run([sys.executable, os.path.join(ROOT, "tools", "modeldoctor.py"), os.path.join(glb, "scale_squash.glb")])
        step("доктор моделей: канал Scale из одних единиц (Blender пишет его всегда) — без тревоги", "масштаб" not in df.stdout,
             "" if "масштаб" not in df.stdout else "ложная тревога")
        step("доктор моделей: настоящий сквош 1 -> 1.5 — тревога есть", "масштаб" in ds.stdout,
             "" if "масштаб" in ds.stdout else "НЕ ПОЙМАНО — проверка бесполезна")

        # --- персонаж из чужих анимаций: роли, отдельные файлы, снос, смерть по умолчанию ---
        def conv(src, out_name, *opts):
            o = os.path.join(tmp, out_name)
            r = run(["cmd", "/c", mt, "oss", os.path.join(glb, src), o] + list(opts))
            return r.stdout, o

        ref_o = os.path.join(tmp, "out_puppet")  # puppet.glb без настроек: эталон кадров walk/idle/death/attack
        ref = clip_frames(os.path.join(ref_o, "model.oss"), os.path.join(ref_o, "model.aaf"))

        # (а) роли угадываются по имени: Running -> walk, Standing_Idle -> idle, Slash 01 -> attack, Dying -> death
        log, o = conv("puppet_named.glb", "out_named", "--unit")
        got = clip_frames(os.path.join(o, "model.oss"), os.path.join(o, "model.aaf"))
        same = set(got) == {"walk", "idle", "death", "attack"} and all(clips_diff(got[n], ref[n]) < 1e-5 for n in got if n in ref)
        step("роли по имени: Running/Standing_Idle/Dying/Slash 01 становятся walk/idle/death/attack, кадры те же, что у исходных клипов",
             same, "" if same else "клипы %s" % sorted(got))
        log0, o0 = conv("puppet_named.glb", "out_named_off", "--no-guess")
        got0 = clip_frames(os.path.join(o0, "model.oss"), os.path.join(o0, "model.aaf"))
        step("проверка угадывания не пустая: с --no-guess имена остаются «как в файле» (running, standing_idle...)",
             "walk" not in got0 and "running" in got0, "" if "walk" not in got0 else "НЕ ПОЙМАНО — проверка бесполезна")

        dr = run([sys.executable, os.path.join(ROOT, "tools", "modeldoctor.py"), os.path.join(glb, "puppet_named.glb")]).stdout
        predicted = dict(re.findall(r"клип «([^»]+)».*?→ станет «(\w+)»", dr))
        want_roles = {"Running": "walk", "Standing_Idle": "idle", "Dying": "death", "Slash 01": "attack"}
        step("доктор заранее показывает те же роли, что потом делает конвертер (Running -> walk ...)",
             predicted == want_roles and set(predicted.values()) == set(got), "" if predicted == want_roles else "доктор сказал %s" % predicted)

        # (б) явная роль сильнее угадывания: walk = «Slash» (кадры атаки), а Running остаётся своим клипом
        log, o = conv("puppet_named.glb", "out_named_role", "--unit", "--role", "walk=Slash")
        got = clip_frames(os.path.join(o, "model.oss"), os.path.join(o, "model.aaf"))
        ok = "walk" in got and "running" in got and clips_diff(got["walk"], ref["attack"]) < 1e-5 and clips_diff(got["running"], ref["walk"]) < 1e-5
        step("явная роль: clips = { walk = \"Slash\" } — walk получает кадры «Slash 01», «Running» остаётся отдельным клипом",
             ok, "" if ok else "клипы %s" % sorted(got))
        log, _ = conv("puppet_named.glb", "out_named_bad", "--unit", "--role", "walk=NoSuchClip")
        step("явная роль с несуществующей анимацией — предупреждение с перечнем того, что есть в файле",
             "no animation like" in log, log.strip()[-200:])

        # (в) анимации из ДРУГОГО файла на том же скелете: персонаж без анимаций + файл «только ходьба» с другим порядком узлов
        log, o = conv("puppet_rig.glb", "out_extra", "--unit", "--no-fall", "--extra", "walk=" + os.path.join(glb, "puppet_walkfile.glb"))
        got = clip_frames(os.path.join(o, "model.oss"), os.path.join(o, "model.aaf"))
        ok = "walk" in got and clips_diff(got["walk"], ref["walk"]) < 1e-5
        step("анимация из другого файла: walk из puppet_walkfile.glb (узлы с другими номерами) переносится по именам костей, кадры те же",
             ok, "" if ok else "%s | расхождение %s" % (sorted(got), clips_diff(got.get("walk", []), ref["walk"])))
        log, _ = conv("walker.glb", "out_extra_bad", "--unit", "--extra", "walk=" + os.path.join(glb, "puppet.glb"))
        step("анимация со ЧУЖОГО скелета — понятная ошибка про имена костей", "ERROR" in log and "bone names do not match" in log,
             log.strip()[-220:])

        # (г) смерть по умолчанию: нет клипа death — тело падает назад (проверка геометрией, независимо от конвертера)
        log, o = conv("puppet_rig.glb", "out_fall", "--unit")
        rng = {n: (a, b) for n, a, b, _ in c3models.read_aaf(os.path.join(o, "model.aaf"))}
        if "death" not in rng or "idle" not in rng:
            step("смерть по умолчанию: клип death достроен", False, "клипы %s" % sorted(rng))
        else:
            oss = os.path.join(o, "model.oss")
            d0, d1 = rng["death"]
            rest, first, mid, last = (skinned(oss, rng["idle"][0]), skinned(oss, d0), skinned(oss, (d0 + d1) // 2), skinned(oss, d1))
            tol = 2e-3
            ok_first = abs(first - rest).max() < tol  # начало падения — поза покоя, без скачка
            ok_floor = abs(last[:, 2].min() - rest[:, 2].min()) < tol  # лёг на уровень земли, не под неё и не над ней
            ok_lies = (abs(last[:, 1].min() - rest[:, 2].min()) < tol and abs(last[:, 1].max() - rest[:, 2].max()) < tol  # рост стал глубиной
                       and abs((last[:, 2].max() - last[:, 2].min()) - (rest[:, 1].max() - rest[:, 1].min())) < tol)    # толщина стала высотой
            ok_down = last[:, 2].max() < mid[:, 2].max() < first[:, 2].max()  # голова опускается
            ok_back = last[:, 1].max() > rest[:, 1].max() + 0.5  # голова назад (+Y: у игры «вперёд» — −Y)
            good = ok_first and ok_floor and ok_lies and ok_down and ok_back
            step("смерть по умолчанию: тело падает назад и ложится на землю (начало = поза покоя, пол на месте, рост -> глубина)", good,
                 "" if good else "first %s floor %s lies %s down %s back %s" % (ok_first, ok_floor, ok_lies, ok_down, ok_back))
        step("своя смерть не затирается: у puppet.glb (есть death) падение не строится", "falls backwards" not in conv("puppet.glb", "out_fall2", "--unit")[0])
        step("падение выключается: --no-fall — клипа death нет",
             "death" not in {n for n, *_ in c3models.read_aaf(os.path.join(conv("puppet_rig.glb", "out_nofall", "--unit", "--no-fall")[1], "model.aaf"))})

        # (д) запечённое движение вперёд (root motion) убирается; контроль — без этого клип уезжает на 2 м
        log_d, o_d = conv("walker_drift.glb", "out_drift", "--unit")
        log_f, o_f = conv("walker_flat.glb", "out_flat", "--unit")
        got_d = clip_frames(os.path.join(o_d, "model.oss"), os.path.join(o_d, "model.aaf"))
        got_f = clip_frames(os.path.join(o_f, "model.oss"), os.path.join(o_f, "model.aaf"))
        diff = clips_diff(got_d["walk"], got_f["walk"])
        good = diff < 1e-4 and "removed" in log_d and "removed" not in log_f and len(got_d["walk"]) == 40
        step("снос вперёд убран: ходьба с root motion 2 м/цикл даёт те же кадры, что такая же «на месте» (расхождение %.1e)" % diff, good,
             "" if good else "расхождение %s, кадров %d" % (diff, len(got_d["walk"])))
        log_k, o_k = conv("walker_drift.glb", "out_keep", "--unit", "--keep-drift")

        def travel(o):  # на сколько метров уходит центр модели от первого кадра ходьбы к последнему (по независимому чтению)
            rng = {n: (a, b) for n, a, b, _ in c3models.read_aaf(os.path.join(o, "model.aaf"))}
            a, b = rng["walk"]
            oss = os.path.join(o, "model.oss")
            return float(abs(skinned(oss, b)[:, :2].mean(axis=0) - skinned(oss, a)[:, :2].mean(axis=0)).max())
        t_keep, t_gone = travel(o_k), travel(o_d)
        step("проверка сноса не пустая: центр модели за клип уходит на %.2f м с --keep-drift и на %.2f м без сноса" % (t_keep, t_gone),
             t_keep > 1.5 and t_gone < 0.3, "" if t_keep > 1.5 and t_gone < 0.3 else "НЕ ПОЙМАНО — проверка бесполезна")

        # --- заготовка персонажа одной командой: tools/newunit.py ---
        nu = os.path.join(tmp, "newunit")
        rn = run([sys.executable, os.path.join(ROOT, "tools", "newunit.py"), os.path.join(glb, "puppet_named.glb"), "--id", "demo_hero",
                  "--out", nu, "--anim", "death=" + os.path.join(glb, "puppet_walkfile.glb")])
        mod_dir = os.path.join(nu, "demo_hero")
        cl = open(os.path.join(mod_dir, "content.lua"), encoding="utf-8").read() if os.path.isfile(os.path.join(mod_dir, "content.lua")) else ""
        good = (rn.returncode == 0 and 'file = "models/puppet_named.glb"' in cl and 'sid = "mldemohero"' in cl
                and 'death = "models/puppet_walkfile.glb"' in cl and os.path.isfile(os.path.join(mod_dir, "models", "puppet_walkfile.glb"))
                and os.path.isfile(os.path.join(mod_dir, "manifest.lua")) and "чисто" in rn.stdout)
        step("newunit: из .glb получается папка мода (content.lua, manifest.lua, models/), проходит modcheck",
             good, "" if good else (rn.stdout + rn.stderr).strip()[-300:])
        if os.path.isdir(os.path.join(args.game, "data", "actors")) and good:
            cr = run(["cmd", "/c", os.path.join(ROOT, "tools", "content_test", "run.bat"), args.game, os.path.join(tmp, "newunit_out"), mod_dir])
            errs = [l for l in cr.stdout.splitlines() if l.startswith("[ERROR]")]
            built = "=== 5 file(s)" in cr.stdout and "taken from models/puppet_walkfile.glb" in cr.stdout
            step("newunit: заготовка собирается Content::Generate на файлах игры без ошибок (юнит, анимация из второго файла)",
                 not errs and built, "; ".join(errs[:2]) if errs else ("" if built else cr.stdout.strip()[-300:]))
        # заготовка без отдельных анимаций тоже должна быть рабочей
        rn2 = run([sys.executable, os.path.join(ROOT, "tools", "newunit.py"), os.path.join(glb, "puppet_named.glb"), "--id", "plain_hero", "--out", nu])
        step("newunit: заготовка без --anim проходит modcheck", rn2.returncode == 0 and "чисто" in rn2.stdout, (rn2.stdout + rn2.stderr).strip()[-200:])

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

        # одна картинка больше предела (4224 > 4096) должна ужиматься, а не уходить в игру как есть (был DDS 85 МБ у юнита)
        outb = os.path.join(tmp, "out_bigtex")
        rb = run(["cmd", "/c", mt, "osm", os.path.join(glb, "bigtex.glb"), outb])
        okb = "(4096x4096)" in rb.stdout
        step("одна текстура 4224x4224 ужимается до предела 4096", okb, "" if okb else rb.stdout.strip()[-200:])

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
