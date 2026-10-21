#!/usr/bin/env python3
"""Доктор моделей: смотрит .glb из Blender и по-русски говорит, что с ним будет в игре — ДО запуска игры.

    python tools/modeldoctor.py model.glb

Не нужен ни MSVC, ни игра, ни numpy: только Python. Читает то же, что и конвертер модлоадера (core/ModelConvert.cpp),
и предупреждает о том, что конвертер сделает молча или вынужден будет отклонить:

  * больше 42 костей (предел игры) — конвертер сольёт лишние мелкие кости в предков, отчёт покажет сколько;
  * вершины, зависящие от нескольких костей (игра двигает вершину ОДНОЙ — сильнейшей);
  * нет анимации / имена клипов не как у игры / анимация масштаба (в .oss масштаба кости нет);
  * размер модели (юнит игры ~2 м), число треугольников, текстуры.

Код возврата: 0 — можно грузить, 1 — есть то, что модлоадер отклонит, 2 — не удалось прочитать файл.
Это советчик, а не замена игры: как модель выглядит в партии, видно только там.
"""
import json
import math
import struct
import sys

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

GAME_BONES = 42
COMPONENT = {5120: ("b", 1), 5121: ("B", 1), 5122: ("h", 2), 5123: ("H", 2), 5125: ("I", 4), 5126: ("f", 4)}
TYPE_COUNT = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT2": 4, "MAT3": 9, "MAT4": 16}
GAME_CLIPS = ("walk", "idle", "attack", "death", "run", "attack0", "attack1", "idle0", "idle1", "death0", "death1")

# Какая анимация годится на какую роль игры — ТО ЖЕ, что GuessAnim в core/ModelConvert.cpp (держать в паре: tools/anim_test/run.py
# сверяет предсказание доктора с тем, что делает конвертер). Слово имени (WalkForward -> walk, forward) начинается с ключевого.
ROLE_WORDS = {
    "walk": ["walk", "run", "jog", "sprint", "march", "locomotion", "stride", "move"],
    "idle": ["idle", "stand", "breath", "rest", "wait", "relax"],
    "attack": ["attack", "shoot", "shot", "fire", "firing", "slash", "strike", "punch", "kick", "swing", "stab", "fight", "melee", "cast", "throw"],
    "death": ["death", "die", "dying", "dead", "killed", "defeat", "fall"],
}


def clip_raw(name):
    """Имя без «Armature|» и «.001», регистр сохранён (как ClipRaw в конвертере)."""
    name = name.split("|")[-1]
    dot = name.find(".")
    return name[:dot] if dot > 0 else name


def clip_name(name):
    """Имя клипа в игре (как ClipName в конвертере): нижний регистр, пробел/кавычка/запятая -> _."""
    return "".join("_" if c in ' ",' else c.lower() for c in clip_raw(name))


def name_words(raw):
    """Слова имени: граница — не буква/цифра и переход строчная -> Заглавная (как NameWords в конвертере)."""
    words, cur = [], ""
    for i, ch in enumerate(raw):
        if not ch.isalnum():
            if cur:
                words.append(cur)
            cur = ""
            continue
        if ch.isupper() and i > 0 and raw[i - 1].islower() and cur:
            words.append(cur)
            cur = ""
        cur += ch.lower()
    if cur:
        words.append(cur)
    return words


def assign_roles(raw_names):
    """{номер анимации: роль}, как это делает конвертер без явных clips: роль, которой нет среди имён, получает анимацию
    по ключевым словам; уже подходящие имена (walk, walk_cycle, idle2, attack1...) остаются как есть."""
    names = [clip_name(r) for r in raw_names]
    taken = [False] * len(raw_names)
    out = {}
    for role in ("walk", "idle", "attack", "death"):
        if any(n.startswith(role) for n in names):
            continue
        pick = None
        for key in ROLE_WORDS[role]:
            for i, raw in enumerate(raw_names):
                if not taken[i] and any(w.startswith(key) for w in name_words(raw)):
                    pick = i
                    break
            if pick is not None:
                break
        if pick is None:
            continue
        taken[pick] = True
        names[pick] = role
        out[pick] = role
    return out


class Report:
    def __init__(self):
        self.lines = []
        self.bad = False

    def ok(self, text):
        self.lines.append("  ✔ " + text)

    def info(self, text):
        self.lines.append("    " + text)

    def warn(self, text):
        self.lines.append("  ⚠ " + text)

    def error(self, text):
        self.bad = True
        self.lines.append("  ✖ " + text)

    def head(self, text):
        self.lines.append("\n" + text)


def load_glb(path):
    data = open(path, "rb").read()
    if len(data) < 20 or data[:4] != b"glTF":
        raise ValueError("это не .glb (нужен экспорт «glTF Binary (.glb)», а не .gltf и не .fbx)")
    pos, js, binchunk = 12, None, b""
    while pos + 8 <= len(data):
        length, kind = struct.unpack_from("<II", data, pos)
        body = data[pos + 8:pos + 8 + length]
        if kind == 0x4E4F534A:
            js = json.loads(body.decode("utf-8"))
        elif kind == 0x004E4942 and not binchunk:
            binchunk = body
        pos += 8 + length + (-length % 4)
    if js is None:
        raise ValueError("в .glb нет блока JSON")
    return js, binchunk


def read_accessor(js, blob, index):
    acc = js["accessors"][index]
    view = js["bufferViews"][acc["bufferView"]]
    fmt, size = COMPONENT[acc["componentType"]]
    n = TYPE_COUNT[acc["type"]]
    stride = view.get("byteStride") or size * n
    base = view.get("byteOffset", 0) + acc.get("byteOffset", 0)
    out = []
    for i in range(acc["count"]):
        out.append(struct.unpack_from("<" + fmt * n, blob, base + i * stride))
    return out, acc


def png_size(blob):
    if blob[:8] == b"\x89PNG\r\n\x1a\n":
        return struct.unpack(">II", blob[16:24])
    if blob[:2] == b"\xff\xd8":  # JPEG: ищем маркер SOF
        i = 2
        while i + 9 < len(blob):
            if blob[i] != 0xFF:
                i += 1
                continue
            marker = blob[i + 1]
            if marker in (0xC0, 0xC1, 0xC2):
                h, w = struct.unpack(">HH", blob[i + 5:i + 9])
                return w, h
            i += 2 + struct.unpack(">H", blob[i + 2:i + 4])[0]
    return None


def analyze(path):
    js, blob = load_glb(path)
    rep = Report()
    nodes = js.get("nodes", [])
    meshes = js.get("meshes", [])
    skins = js.get("skins", [])
    anims = js.get("animations", [])

    rep.head("Файл")
    rep.info("%s, %d КБ: узлов %d, мешей %d, скинов %d, анимаций %d" %
             (path, (len(blob) + 1023) // 1024, len(nodes), len(meshes), len(skins), len(anims)))

    # ---- геометрия ----
    verts = tris = 0
    lo, hi = [1e9] * 3, [-1e9] * 3
    blended = total_skinned = 0
    per_joint = {}
    influences_over_4 = False
    for mesh in meshes:
        for prim in mesh.get("primitives", []):
            if prim.get("mode", 4) != 4:
                continue
            attrs = prim["attributes"]
            pts, acc = read_accessor(js, blob, attrs["POSITION"])
            verts += len(pts)
            for p in pts:
                for k in range(3):
                    lo[k], hi[k] = min(lo[k], p[k]), max(hi[k], p[k])
            tris += (js["accessors"][prim["indices"]]["count"] if "indices" in prim else len(pts)) // 3
            if "JOINTS_1" in attrs:
                influences_over_4 = True
            if "JOINTS_0" in attrs and "WEIGHTS_0" in attrs:
                joints, _ = read_accessor(js, blob, attrs["JOINTS_0"])
                weights, wacc = read_accessor(js, blob, attrs["WEIGHTS_0"])
                norm = wacc.get("normalized") or wacc["componentType"] != 5126
                scale = {5121: 255.0, 5123: 65535.0}.get(wacc["componentType"], 1.0) if norm else 1.0
                for j, w in zip(joints, weights):
                    ws = [x / scale for x in w]
                    total = sum(ws) or 1.0
                    best = max(range(4), key=lambda k: ws[k])
                    per_joint[j[best]] = per_joint.get(j[best], 0) + 1
                    total_skinned += 1
                    if sorted(ws, reverse=True)[1] / total > 0.3:
                        blended += 1

    rep.head("Геометрия")
    rep.info("вершин %d, треугольников %d" % (verts, tris))
    if tris == 0:
        rep.error("в файле нет треугольных мешей — нечего конвертировать")
    elif tris > 20000:
        rep.warn("%d треугольников — много для юнита: толпы таких сильно просадят FPS. Удобно до ~5–10 тыс. (Decimate в Blender)" % tris)
    else:
        rep.ok("число треугольников нормальное")
    if verts:
        size = [hi[k] - lo[k] for k in range(3)]
        rep.info("габариты: ширина %.2f × глубина %.2f × высота %.2f (единицы Blender, метры)" % (size[0], size[2], size[1]))
        # Родные пехотинцы (из .oss игры): высота 2.0–2.3 м (сердюк 2.26, лучник 2.01), вместе с руками ~1.4–1.5 м в ширину.
        if size[1] > 4.5 or max(size) > 12:
            rep.warn("модель огромная: родной пехотинец игры высотой ~2.0–2.3 м. В content.lua: model = { scale = %.2f } или уменьшите в Blender" % (2.2 / size[1]))
        elif size[1] < 1.2:
            rep.warn("модель мелкая: родной пехотинец игры высотой ~2.0–2.3 м, вместе с руками ~1.4 м в ширину. "
                     "В content.lua: model = { scale = %.2f } или увеличьте в Blender" % (2.2 / max(size[1], 1e-6)))
        elif size[1] < 1.9:
            rep.warn("модель заметно ниже родных юнитов (~2.0–2.3 м): в строю она будет выглядеть мелкой. Можно model = { scale = %.2f }" % (2.2 / size[1]))
        else:
            rep.ok("рост %.2f м — как у родных юнитов (~2.0–2.3 м)" % size[1])

    # ---- скелет ----
    rep.head("Скелет")
    joint_total = sum(len(s.get("joints", [])) for s in skins)
    used = len(per_joint)
    if not skins:
        rep.info("скинов нет: модель жёсткая (статичная либо части двигаются целиком, как лопасти мельницы)")
    else:
        rep.info("суставов в скине %d, из них реально несут вершины %d" % (joint_total, used))
        if used <= GAME_BONES:
            rep.ok("костей, которые двигают вершины, %d ≤ %d — в пределе игры" % (used, GAME_BONES))
        else:
            rep.warn("костей, двигающих вершины, %d > %d (предел игры). Конвертер сам сольёт лишние мелкие кости "
                     "(пальцы — в кисть, скручивающие — в основную) в ближайшего предка; сольётся %d. Те кости потеряют "
                     "независимое движение. Лучше сами упростите арматуру в Blender, если это важно" % (used, GAME_BONES, used - GAME_BONES))
        if total_skinned:
            pct = 100.0 * blended / total_skinned
            if pct > 5:
                rep.warn("%.0f%% вершин зависят от нескольких костей сразу. Игра двигает вершину ОДНОЙ (самой сильной) костью — "
                         "суставы будут «жёстче», чем в Blender. Weight Paint → Limit Total = 1, Normalize All, чтобы видеть это заранее" % pct)
            else:
                rep.ok("вершины почти везде привязаны к одной кости (%.0f%% смешанных)" % pct)
        if influences_over_4:
            rep.warn("у вершин больше 4 влияний (JOINTS_1) — читаются только первые 4")

    # ---- анимация ----
    rep.head("Анимация")
    if not anims:
        rep.warn("анимаций нет: модель станет одной позой (клип idle). Юнит будет скользить без движения. "
                 "В Blender: Always Sample Animations, каждая Action / NLA-дорожка — отдельный клип")
    else:
        scaled = False
        raws = [clip_raw(a.get("name") or "clip%d" % i) for i, a in enumerate(anims)]
        guessed = assign_roles(raws)
        for ai, a in enumerate(anims):
            dur = 0.0
            for ch in a.get("channels", []):
                samp = a["samplers"][ch["sampler"]]
                if ch["target"].get("path") == "scale" and not scaled:
                    # Blender с «Always Sample Animations» пишет канал масштаба у каждой кости, даже если он всегда 1,1,1 —
                    # тревожим только тогда, когда масштаб правда меняется (тот же порог 2%, что у конвертера).
                    vals, _ = read_accessor(js, blob, samp["output"])
                    if samp.get("interpolation") == "CUBICSPLINE":
                        vals = vals[1::3]  # тройки (вход-касательная, значение, выход-касательная): нужны только значения
                    scaled = any(abs(c - 1.0) > 0.02 for v in vals for c in v)
                times, _ = read_accessor(js, blob, samp["input"])
                if times:
                    dur = max(dur, times[-1][0])
            name = (a.get("name") or "?").split("|")[-1].strip().lower()
            if ai in guessed:
                mark = "  → станет «%s» (угадано по имени; выбрать другой: clips = { %s = \"...\" })" % (guessed[ai], guessed[ai])
            elif any(name.startswith(c) for c in GAME_CLIPS):
                mark = ""
            else:
                mark = "  (имя не похоже на роль игры — станет отдельным клипом, логика юнита его не вызовет; назначить роль: clips = { walk = \"%s\" })" % raws[ai]
            rep.info("клип «%s»: %.2f с ≈ %d кадров при 30 fps%s" % (a.get("name") or "?", dur, round(dur * 30), mark))
        covered = {clip_name(r) for r in raws} | set(guessed.values())
        have = lambda role: any(n.startswith(role) for n in covered)
        if not have("walk"):
            rep.warn("нет ходьбы (walk, run...): юнит будет скользить в стойке. Назовите клип walk или добавьте файл: "
                     "animations = { walk = \"models/walk.glb\" }")
        if not have("idle"):
            rep.warn("нет стойки (idle): возьмётся первый клип файла")
        if not have("attack"):
            rep.warn("нет атаки (attack, shoot, slash...): при выстреле/ударе юнит будет стоять — attack достроится из idle")
        if not have("death"):
            rep.warn("нет смерти (death, die...): модлоадер сам построит падение назад; своя: animations = { death = \"models/die.glb\" }")
        rep.info("анимации из ОТДЕЛЬНЫХ файлов (Mixamo): animations = { walk = \"models/walk.glb\", ... } — подробнее CHARACTERS.md")
        if scaled:
            rep.warn("в анимации есть масштаб (Scale) — в формате игры у кости масштаба нет, сквош/стретч пропадёт")

    # ---- текстуры ----
    rep.head("Текстуры")
    images = js.get("images", [])
    if not images:
        rep.warn("картинок нет: модель будет одного цвета (цвета материалов). Запеките текстуру или задайте её в материале")
    for i, im in enumerate(images):
        if "bufferView" in im:
            v = js["bufferViews"][im["bufferView"]]
            start = v.get("byteOffset", 0)
            dim = png_size(blob[start:start + v["byteLength"]])
            rep.info("картинка %d: %s" % (i, "%d×%d" % dim if dim else "формат не распознан"))
            if dim and max(dim) > 4096:
                rep.warn("картинка больше 4096 — конвертер уменьшит")
    rep.info("модлоадер склеивает картинки материалов в один атлас (по умолчанию до 512 для юнитов, до 4096 для зданий)")

    # ---- итог ----
    rep.head("Куда смотрит модель")
    rep.info("У игры «вперёд» — ось −Y (в Blender: вид спереди, Numpad 1 — лицо должно смотреть НА вас). Лицо в файле видно только в текстуре, "
             "поэтому доктор угадать не может. Если в игре юнит смотрит боком или задом: в content.lua model = { rotate = 90 } (или -90, 180) — "
             "это поворот вокруг вертикали в градусах, вершины и анимация поворачиваются вместе.")

    rep.head("Итог")
    if rep.bad:
        rep.error("есть то, что модлоадер отклонит. Исправьте пункты ✖ выше")
    else:
        rep.ok("файл можно отдавать модлоадеру: model { file = \"...\" } или unit { model = { file = \"...\" } }")
    return rep


def main(argv):
    if len(argv) != 2 or argv[1] in ("-h", "--help"):
        print(__doc__)
        return 2
    try:
        rep = analyze(argv[1])
    except (OSError, ValueError, KeyError, json.JSONDecodeError) as e:
        print("не удалось прочитать модель: %s" % e)
        return 2
    print("\n".join(rep.lines))
    return 1 if rep.bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
