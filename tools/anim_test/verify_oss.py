"""Независимая проверка .oss/.aaf, полученных из .glb: позы считаются заново по правилам glTF и сверяются с файлами.

    python tools/anim_test/verify_oss.py <model.glb> <model.oss> <model.aaf> [часть] [масштаб]

Что проверяется (код конвертера здесь НЕ используется):
  1. кадр 0 — поза покоя: позиции вершин совпадают с рассчитанными по glTF;
  2. каждый кадр каждого клипа: позиции вершин, посчитанные по формуле игры p' = R(q)ᵀ·p + t из .oss, совпадают с
     позами glTF в тот же момент (сустав*обратная матрица привязки для скина; мировая матрица узла для жёстких деталей).
     Вершины с несколькими весами игра двигает одной костью — для них расхождение ожидаемо, оно только докладывается;
  3. структура: ни байта лишнего, веса = 1, кости в диапазоне, индексы в диапазоне, кватернионы единичные;
  4. .aaf: клипы в пределах кадров .oss, идут подряд, есть запасной кадр после последнего;
  5. обход треугольников и оси: знак объёма меша совпадает со знаком у родных моделей игры.
"""
import json
import math
import os
import struct
import sys

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "formats"))
import c3models  # noqa: E402

GAME = r"C:\Program Files (x86)\Steam\steamapps\common\Cossacks 3"

SPECIAL = {"stage1", "stage2", "stage3", "stage4", "death1", "death2", "attach", "stage1a", "stage2a", "stage3a",
           "stage4a", "death1a", "death2a", "anim", "anim2"}


def part_of(name):
    n = name.lower()
    if "." in n:
        n = n[:n.index(".")]
    return n if n in SPECIAL else ""


# ---------- glTF ----------

def load_glb(path):
    d = open(path, "rb").read()
    assert struct.unpack_from("<I", d, 0)[0] == 0x46546C67
    off, js, binary = 12, None, b""
    while off + 8 <= len(d):
        ln, tp = struct.unpack_from("<II", d, off)
        chunk = d[off + 8: off + 8 + ln]
        if tp == 0x4E4F534A:
            js = json.loads(chunk)
        elif tp == 0x004E4942:
            binary = chunk
        off += 8 + ((ln + 3) & ~3)
    return js, binary


DT = {5120: "i1", 5121: "u1", 5122: "<i2", 5123: "<u2", 5125: "<u4", 5126: "<f4"}
NC = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}


def accessor(js, binary, idx):
    a = js["accessors"][idx]
    bv = js["bufferViews"][a["bufferView"]]
    n, dt = NC[a["type"]], np.dtype(DT[a["componentType"]])
    stride = bv.get("byteStride", n * dt.itemsize)
    base = bv.get("byteOffset", 0) + a.get("byteOffset", 0)
    out = np.zeros((a["count"], n), np.float64)
    for i in range(a["count"]):
        out[i] = np.frombuffer(binary, dt, n, base + i * stride).astype(np.float64)
    if a.get("normalized"):
        out /= np.iinfo(dt).max
    return out


def qmat(q):
    x, y, z, w = q
    return np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                     [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                     [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])


def trs_matrix(t, q, s):
    m = np.eye(4)
    m[:3, :3] = qmat(q) * np.array(s)[None, :]
    m[:3, 3] = t
    return m


def node_trs(node):
    if "matrix" in node:
        m = np.array(node["matrix"]).reshape(4, 4).T
        return None, m
    return (node.get("translation", [0, 0, 0]), node.get("rotation", [0, 0, 0, 1]), node.get("scale", [1, 1, 1])), None


def slerp(a, b, u):
    a, b = np.array(a, float), np.array(b, float)
    d = a @ b
    if d < 0:
        b, d = -b, -d
    if d > 0.9995:
        r = a + u * (b - a)
    else:
        th = math.acos(min(1, d))
        r = (math.sin((1 - u) * th) * a + math.sin(u * th) * b) / math.sin(th)
    return r / np.linalg.norm(r)


def sample(times, values, interp, u_time, is_quat, period=0.0):
    n = len(times)
    step = 3 if interp == "CUBICSPLINE" else 1

    def val(i, which=1):
        return values[i * step + (which if step == 3 else 0)]

    if period > 0 and n >= 2:
        # зацикленный клип без замыкающего дубля: после последнего ключа — плавно к первому ключу СЛЕДУЮЩЕГО оборота
        # (он наступает через period после первого)
        if u_time < times[0]:
            u_time += period
        if u_time > times[-1]:
            gap = times[0] + period - times[-1]
            u = min(1.0, (u_time - times[-1]) / gap) if gap > 1e-12 else 0.0
            a, b = np.array(val(n - 1), float), np.array(val(0), float)
            if interp == "STEP":
                r = a
            elif is_quat:
                r = slerp(a, b, u)
            else:
                r = (1 - u) * a + u * b
            return r / np.linalg.norm(r) if is_quat else r
    if u_time <= times[0] or n == 1:
        r = val(0)
    elif u_time >= times[-1]:
        r = val(n - 1)
    else:
        k = max(i for i in range(n - 1) if times[i] <= u_time)
        dt = times[k + 1] - times[k]
        u = (u_time - times[k]) / dt
        if interp == "STEP":
            r = val(k)
        elif interp == "CUBICSPLINE":
            u2, u3 = u * u, u * u * u
            r = ((2 * u3 - 3 * u2 + 1) * val(k) + (u3 - 2 * u2 + u) * dt * val(k, 2) +
                 (-2 * u3 + 3 * u2) * val(k + 1) + (u3 - u2) * dt * val(k + 1, 0))
        elif is_quat:
            r = slerp(val(k), val(k + 1), u)
        else:
            r = (1 - u) * val(k) + u * val(k + 1)
    r = np.array(r, float)
    return r / np.linalg.norm(r) if is_quat else r


class Scene:
    def __init__(self, js, binary):
        self.js, self.bin = js, binary
        self.nodes = js["nodes"]
        self.parent = {}
        for i, n in enumerate(self.nodes):
            for c in n.get("children", []):
                self.parent[c] = i
        self.roots = js["scenes"][js.get("scene", 0)]["nodes"]
        self.anims = []
        for a in js.get("animations", []):
            chans = []
            for c in a["channels"]:
                s = a["samplers"][c["sampler"]]
                if c["target"]["path"] == "weights":
                    continue
                chans.append((c["target"]["node"], c["target"]["path"], s.get("interpolation", "LINEAR"),
                              accessor(js, binary, s["input"])[:, 0], accessor(js, binary, s["output"])))
            self.anims.append((a.get("name", ""), chans))

    def world(self, anim, t, period=0.0):
        local = {}
        for i, n in enumerate(self.nodes):
            trs, mat = node_trs(n)
            local[i] = {"m": mat, "t": None if trs is None else [np.array(trs[0], float), np.array(trs[1], float), np.array(trs[2], float)]}
        if anim is not None:
            for node, path, interp, times, values in anim[1]:
                v = sample(times, values, interp, t, path == "rotation", period)
                slot = local[node]
                if slot["t"] is None:  # узел с matrix: разложим для анимации
                    m = slot["m"]
                    sc = [np.linalg.norm(m[:3, c]) for c in range(3)]
                    slot["t"] = [m[:3, 3].copy(), np.array([0, 0, 0, 1.0]), np.array(sc)]
                slot["t"][{"translation": 0, "rotation": 1, "scale": 2}[path]] = v
        cache = {}

        def w(i):
            if i in cache:
                return cache[i]
            s = local[i]
            m = s["m"] if s["t"] is None else trs_matrix(*s["t"])
            if i in self.parent:
                m = w(self.parent[i]) @ m
            cache[i] = m
            return m
        return {i: w(i) for i in range(len(self.nodes))}


def collect(scene, part):
    """Вершины части в порядке обхода конвертера: (узел меша, индекс вершины, позиция, joints/weights или None)."""
    js, binary = scene.js, scene.bin
    verts, order = [], []

    def visit(i):
        n = scene.nodes[i]
        if "mesh" in n:
            skin = js["skins"][n["skin"]] if "skin" in n else None
            ibm = None
            if skin is not None and "inverseBindMatrices" in skin:
                ibm = [m.reshape(4, 4).T for m in accessor(js, binary, skin["inverseBindMatrices"])]
            for prim in js["meshes"][n["mesh"]]["primitives"]:
                at = prim["attributes"]
                p = accessor(js, binary, at["POSITION"])
                jn = accessor(js, binary, at["JOINTS_0"]) if skin is not None else None
                wt = accessor(js, binary, at["WEIGHTS_0"]) if skin is not None else None
                for k in range(len(p)):
                    verts.append({"node": i, "p": p[k], "skin": skin, "ibm": ibm,
                                  "j": None if jn is None else jn[k].astype(int), "w": None if wt is None else wt[k]})
        for c in n.get("children", []):
            visit(c)
    for r in scene.roots:
        if part_of(scene.nodes[r].get("name", "")) == part:
            visit(r)
    return verts


YAW = 0.0  # --yaw <градусы>: поворот вокруг вертикали, как ModelConvert::SetYaw


def expected_positions(scene, verts, anim, t, scale, dominant_only, period=0.0):
    W = scene.world(anim, t, period)
    out = np.zeros((len(verts), 3))
    for i, v in enumerate(verts):
        p = np.append(v["p"], 1.0)
        if v["skin"] is None:
            q = (W[v["node"]] @ p)[:3]
        else:
            joints = v["skin"]["joints"]
            infl = [(v["w"][k], v["j"][k]) for k in range(4) if v["w"][k] > 0]
            if dominant_only:
                infl = [max(infl, key=lambda x: x[0])]
                infl = [(1.0, infl[0][1])]
            tot = sum(w for w, _ in infl)
            q = sum(w * (W[joints[j]] @ (v["ibm"][j] @ p))[:3] for w, j in infl) / tot
        gx, gy, gz = q[0] * scale, -q[2] * scale, q[1] * scale  # (x, -z, y)
        c, sn = math.cos(math.radians(YAW)), math.sin(math.radians(YAW))
        out[i] = [c * gx - sn * gy, sn * gx + c * gy, gz]
    return out


def actual_positions(m, frame):
    pos = np.array(m["pos"])
    out = np.zeros_like(pos)
    for i, ws in enumerate(m["weights"]):
        b = max(ws, key=lambda bw: bw[1])[0]
        fr = m["frames"][frame][b]
        x, y, z, w = fr[3:]
        R = qmat((x, y, z, w)).T  # формула игры: R(q)ᵀ
        out[i] = R @ pos[i] + np.array(fr[:3])
    return out


def signed_volume(m):
    pos = np.array(m["pos"])
    vol = 0.0
    for a, b, c in m["tris"]:
        vol += np.dot(pos[a], np.cross(pos[b], pos[c])) / 6.0
    return vol


def main():
    global YAW
    if "--yaw" in sys.argv:
        k = sys.argv.index("--yaw")
        YAW = float(sys.argv[k + 1])
        del sys.argv[k:k + 2]
    glb, oss, aaf = sys.argv[1:4]
    part = sys.argv[4] if len(sys.argv) > 4 else ""
    scale = float(sys.argv[5]) if len(sys.argv) > 5 else 1.0
    js, binary = load_glb(glb)
    scene = Scene(js, binary)
    verts = collect(scene, part)
    m = c3models.read_oss(oss)
    problems = []

    # --- структура ---
    if m["unparsed"] != 0:
        problems.append("in the .oss %d bytes are left after the last block" % m["unparsed"])
    if len(verts) != len(m["pos"]):
        problems.append("vertex count: glb %d vs oss %d" % (len(verts), len(m["pos"])))
        print("\n".join("FAIL " + p for p in problems))
        sys.exit(1)
    for i, ws in enumerate(m["weights"]):
        if len(ws) != 1 or abs(ws[0][1] - 1) > 1e-6 or not (0 <= ws[0][0] < m["n_bones"]):
            problems.append("vertex %d weights %s" % (i, ws))
            break
    if m["n_bones"] > 42:
        problems.append("more than 42 bones")
    for a, b, c in m["tris"]:
        if max(a, b, c) >= len(m["pos"]):
            problems.append("triangle index out of range")
            break
    for f in range(m["n_frames"]):
        for b in range(m["n_bones"]):
            q = np.array(m["frames"][f][b][3:])
            if abs(np.linalg.norm(q) - 1) > 1e-3:
                problems.append("frame %d bone %d: quaternion length %.4f" % (f, b, np.linalg.norm(q)))
                break

    # --- aaf ---
    clips = c3models.read_aaf(aaf)
    prev_last = 0
    for name, first, last, kind in clips:
        if not (1 <= first <= last < m["n_frames"] - 1):
            problems.append("clip %s %d..%d out of frames (n_frames %d, one spare frame is required)" % (name, first, last, m["n_frames"]))
        if first != prev_last + 1:
            problems.append("clip %s starts at %d, previous ended at %d" % (name, first, prev_last))
        prev_last = last
    if clips and prev_last != m["n_frames"] - 2:
        problems.append("last clip ends at %d, expected n_frames-2 = %d (spare frame)" % (prev_last, m["n_frames"] - 2))

    # --- поза покоя ---
    blend = np.array([v["skin"] is not None and sorted(v["w"], reverse=True)[1] / sum(v["w"]) > 0.3 for v in verts])
    rest_exp = expected_positions(scene, verts, None, 0, scale, False)
    rest_act = actual_positions(m, 0)
    rest_err = np.abs(rest_exp - rest_act).max()
    print("frame 0 (rest): max error %.2e" % rest_err)
    if rest_err > 2e-4:
        problems.append("rest pose differs from glTF by %.2e" % rest_err)
    if not np.allclose(np.array(m["pos"]), rest_exp, atol=2e-4):
        problems.append("bind positions differ from glTF rest")

    # --- клипы ---
    worst_all, worst_blend = 0.0, 0.0
    for name, first, last, kind in clips:
        cand = [a for a in scene.anims if a[0].split("|")[-1].split(".")[0].lower().replace(" ", "_") == name]
        if not cand:
            print("clip %-8s %3d..%3d: no glTF animation with this name (a filled clip?) — skipped" % (name, first, last))
            continue
        anim = cand[0]
        # --- время клипа (правила MODEL_FORMATS.md §9), пересчитанные здесь независимо от конвертера ---
        chans = anim[1]
        end = max((c[3][-1] for c in chans), default=0.0)
        animated = [c for c in chans if len(c[3]) >= 3]  # каналы-«константы» (2 ключа) начало клипа не двигают
        begin = (min(c[3][0] for c in animated) if animated else min((c[3][0] for c in chans), default=0.0))
        span = end - begin
        steps = math.ceil(span * 30 - 1e-3)  # допуск 1e-3 кадра: времена ключей float32 (1.3333334 вместо 1.3333333)
        nframes = last - first + 1
        closed = False
        if steps >= 2:  # последний кадр = первому: в клипе нет повторного кадра
            closed = np.abs(expected_positions(scene, verts, anim, begin, scale, True)
                            - expected_positions(scene, verts, anim, end, scale, True)).max() < 1e-4
        period = 0.0
        if not closed and steps >= 2 and name.startswith(("walk", "idle", "run")):
            gaps = sorted(c[3][1] - c[3][0] for c in animated) or [1 / 30]
            period = span + min(max(gaps[len(gaps) // 2], 1 / 120), 1.0)  # цикл без замыкающего дубля: период = размах + шаг ключей
            want = max(2, int(period * 30 + 0.5))
        else:
            want = steps + 1 - (1 if closed else 0)
        if nframes != want:
            problems.append("clip %s has %d frames, the rules give %d (begin %.4f, end %.4f, %s)"
                            % (name, nframes, want, begin, end, "looped by period" if period else "closed loop" if closed else "one-shot"))
        worst, wb = 0.0, 0.0
        for f in range(first, last + 1):
            k = f - first
            t = begin + k * period / nframes if period else min(begin + k / 30.0, end)
            exp = expected_positions(scene, verts, anim, t, scale, True, period)   # одной костью — как игра
            act = actual_positions(m, f)
            err = np.abs(exp - act).max(axis=1)
            worst = max(worst, err[~blend].max() if (~blend).any() else 0)
            full = expected_positions(scene, verts, anim, t, scale, False, period)  # честный скиннинг Blender
            if blend.any():
                wb = max(wb, np.abs(full - act).max(axis=1)[blend].max())
        print("clip %-8s %3d..%3d (%2d frames): max error of single-bone poses %.2e; blended vertices vs true skinning up to %.3f"
              % (name, first, last, last - first + 1, worst, wb))
        worst_all, worst_blend = max(worst_all, worst), max(worst_blend, wb)
        if worst > 2e-4:
            problems.append("clip %s: poses differ from glTF by %.2e" % (name, worst))
    if m["n_frames"] >= 2:
        last_used, spare = m["n_frames"] - 2, m["n_frames"] - 1
        if not np.allclose(np.array(m["frames"][last_used]), np.array(m["frames"][spare])):
            problems.append("spare frame is not a copy of the last frame")

    # --- обход и оси ---
    ours = signed_volume(m)
    ref = c3models.read_oss(os.path.join(GAME, "data", "actors", "units", "archer.oss"))
    ref_vol = signed_volume(ref)
    same = (ours > 0) == (ref_vol > 0)
    print("signed volume: ours %+.4f, archer.oss %+.4f — %s" % (ours, ref_vol, "same sign (winding/axes ok)" if same else "OPPOSITE SIGN"))
    if not same:
        problems.append("triangle winding/handedness differs from game models (volume sign)")

    print("%d vertices, %d bones, %d frames, %d clips; worst pose error %.2e" % (len(verts), m["n_bones"], m["n_frames"], len(clips), worst_all))
    if problems:
        print("\n".join("FAIL " + p for p in problems))
        sys.exit(1)
    print("ok")


if __name__ == "__main__":
    main()
