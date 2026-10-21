"""Тестовые .glb для конвертера анимированных моделей (без Blender).

  puppet.glb  — скелетный человечек: 7 суставов, 2 материала (картинка с маской цвета игрока в альфе + сплошной
                цвет), вершины с несколькими весами, меч на кости-руке без скина (жёсткая деталь внутри скелета),
                анимации walk / Armature|Idle / death / attack (разные интерполяции, ключи не по сетке 30 fps).
  mill.glb    — здание: статичный дом и часть "anim" (лопасти) с вращением узла без скелета.

    python tools/anim_test/make_glb.py <папка вывода>
"""
import json
import math
import os
import struct
import sys
import zlib

import numpy as np


# ---------- сборка .glb ----------

class Builder:
    def __init__(self):
        self.bin = bytearray()
        self.views, self.accessors = [], []
        self.nodes, self.meshes, self.skins, self.materials = [], [], [], []
        self.images, self.textures, self.samplers, self.animations = [], [], [], []
        self.scene_roots = []

    def _view(self, data):
        while len(self.bin) % 4:
            self.bin.append(0)
        self.views.append({"buffer": 0, "byteOffset": len(self.bin), "byteLength": len(data)})
        self.bin += data
        return len(self.views) - 1

    def accessor(self, arr, gltype, comp, minmax=False, normalized=False):
        arr = np.ascontiguousarray(arr)
        n = arr.shape[0]
        acc = {"bufferView": self._view(arr.tobytes()), "componentType": comp, "count": n, "type": gltype}
        if minmax:
            acc["min"] = arr.min(axis=0).tolist() if arr.ndim > 1 else [float(arr.min())]
            acc["max"] = arr.max(axis=0).tolist() if arr.ndim > 1 else [float(arr.max())]
        if normalized:
            acc["normalized"] = True
        self.accessors.append(acc)
        return len(self.accessors) - 1

    def node(self, name, t=None, r=None, s=None, mesh=None, skin=None, children=None):
        n = {"name": name}
        if t is not None:
            n["translation"] = list(map(float, t))
        if r is not None:
            n["rotation"] = list(map(float, r))
        if s is not None:
            n["scale"] = list(map(float, s))
        if mesh is not None:
            n["mesh"] = mesh
        if skin is not None:
            n["skin"] = skin
        if children:
            n["children"] = children
        self.nodes.append(n)
        return len(self.nodes) - 1

    def png(self, rgba):
        h, w, _ = rgba.shape
        raw = b"".join(b"\x00" + rgba[y].tobytes() for y in range(h))

        def chunk(tag, data):
            c = struct.pack(">I", len(data)) + tag + data
            return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

        data = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) + \
            chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b"")
        self.images.append({"bufferView": self._view(data), "mimeType": "image/png"})
        self.samplers.append({"magFilter": 9729, "minFilter": 9987})
        self.textures.append({"source": len(self.images) - 1, "sampler": len(self.samplers) - 1})
        return len(self.textures) - 1

    def write(self, path, animations=None):
        doc = {"asset": {"version": "2.0", "generator": "make_glb.py"},
               "scene": 0, "scenes": [{"nodes": self.scene_roots}], "nodes": self.nodes,
               "meshes": self.meshes, "accessors": self.accessors, "bufferViews": self.views,
               "buffers": [{"byteLength": len(self.bin)}]}
        for key in ("skins", "materials", "images", "textures", "samplers"):
            if getattr(self, key):
                doc[key] = getattr(self, key)
        if self.animations:
            doc["animations"] = self.animations
        js = json.dumps(doc, separators=(",", ":")).encode()
        js += b" " * (-len(js) % 4)
        binary = bytes(self.bin) + b"\x00" * (-len(self.bin) % 4)
        total = 12 + 8 + len(js) + 8 + len(binary)
        with open(path, "wb") as f:
            f.write(struct.pack("<III", 0x46546C67, 2, total))
            f.write(struct.pack("<II", len(js), 0x4E4F534A) + js)
            f.write(struct.pack("<II", len(binary), 0x004E4942) + binary)

    def animation(self, name, channels):
        """channels: [(node, path, interp, times, values)] ; values — массив (n, 3|4) (CUBICSPLINE: (3n, ...))"""
        samplers, chans = [], []
        for node, path, interp, times, values in channels:
            tin = self.accessor(np.array(times, dtype="<f4"), "SCALAR", 5126, minmax=True)
            comps = 4 if path == "rotation" else 3
            vout = self.accessor(np.array(values, dtype="<f4").reshape(-1, comps), "VEC%d" % comps, 5126)
            samplers.append({"input": tin, "output": vout, "interpolation": interp})
            chans.append({"sampler": len(samplers) - 1, "target": {"node": node, "path": path}})
        self.animations.append({"name": name, "samplers": samplers, "channels": chans})


def box(center, size, uv0=(0.0, 0.0), uv1=(1.0, 1.0)):
    cx, cy, cz = center
    sx, sy, sz = size[0] / 2, size[1] / 2, size[2] / 2
    faces = [
        ((1, 0, 0), [(1, -1, -1), (1, 1, -1), (1, 1, 1), (1, -1, 1)]),
        ((-1, 0, 0), [(-1, -1, 1), (-1, 1, 1), (-1, 1, -1), (-1, -1, -1)]),
        ((0, 1, 0), [(-1, 1, -1), (-1, 1, 1), (1, 1, 1), (1, 1, -1)]),
        ((0, -1, 0), [(-1, -1, 1), (-1, -1, -1), (1, -1, -1), (1, -1, 1)]),
        ((0, 0, 1), [(-1, -1, 1), (1, -1, 1), (1, 1, 1), (-1, 1, 1)]),
        ((0, 0, -1), [(1, -1, -1), (-1, -1, -1), (-1, 1, -1), (1, 1, -1)]),
    ]
    pos, uv, idx = [], [], []
    for _, corners in faces:
        base = len(pos)
        for k, (x, y, z) in enumerate(corners):
            pos.append((cx + x * sx, cy + y * sy, cz + z * sz))
            u = [0, 1, 1, 0][k]
            v = [0, 0, 1, 1][k]
            uv.append((uv0[0] + (uv1[0] - uv0[0]) * u, uv0[1] + (uv1[1] - uv0[1]) * v))
        idx += [base, base + 1, base + 2, base, base + 2, base + 3]  # против часовой при взгляде снаружи
    return np.array(pos, "<f4"), np.array(uv, "<f4"), np.array(idx, "<u2")


def quat(axis, deg):
    a = math.radians(deg) / 2
    x, y, z = axis
    n = math.sqrt(x * x + y * y + z * z)
    s = math.sin(a) / n
    return (x * s, y * s, z * s, math.cos(a))


def translation_matrix_inv(p):
    """Обратная к матрице переноса, по столбцам (как хранит glTF)."""
    m = np.eye(4, dtype="<f4")
    m[:3, 3] = [-p[0], -p[1], -p[2]]
    return m.T.reshape(-1)  # numpy строчный -> glTF по столбцам


def checker_png(alpha_top=True):
    img = np.zeros((32, 32, 4), np.uint8)
    for y in range(32):
        for x in range(32):
            c = 220 if ((x // 8) + (y // 8)) % 2 == 0 else 90
            img[y, x] = (c, c // 2 + 40, 60, 255 if (y < 16) == alpha_top else 0)  # верх — маска цвета игрока
    return img


# ---------- puppet ----------

def trs4(t, q):
    """Матрица 4x4 (строчная numpy) из переноса и кватерниона."""
    x, y, z, w = q
    m = np.eye(4)
    m[:3, :3] = [[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                 [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                 [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]]
    m[:3, 3] = t
    return m


def glb_matrix(m):
    return np.asarray(m, "<f4").T.reshape(-1)  # numpy строчная -> glTF по столбцам


def make_puppet(path, blender_like=False, anims=None, no_mesh=False, shift=False, rename=None):
    """anims — какие анимации записать (None — все); no_mesh — без мешей (файл «только анимации»); shift — лишний узел в начале
    (номера узлов съезжают: анимацию переносят по ИМЕНАМ, не по номерам); rename — {старое имя: новое} для анимаций.
    blender_like: как в экспорте Blender — узел Armature и узел меша с ненулевыми переносом и поворотом, а
    обратные матрицы привязки учитывают матрицу меша: IBM = (мировая поза сустава в покое)^-1 * (матрица меша)."""
    b = Builder()
    tex = b.png(checker_png())
    b.materials = [
        {"name": "skin", "pbrMetallicRoughness": {"baseColorTexture": {"index": tex}}},
        {"name": "cloth", "pbrMetallicRoughness": {"baseColorFactor": [0.8, 0.1, 0.1, 1.0]}},
    ]
    # суставы: имя, родитель, локальный перенос; мировые позиции нужны для обратных матриц привязки
    joints = [("hips", None, (0, 0.9, 0)), ("torso", 0, (0, 0.3, 0)), ("head", 1, (0, 0.35, 0)),
              ("armL", 1, (-0.25, 0.25, 0)), ("armR", 1, (0.25, 0.25, 0)),
              ("legL", 0, (-0.12, 0, 0)), ("legR", 0, (0.12, 0, 0))]
    world = []
    for name, parent, t in joints:
        w = np.array(t, float) + (world[parent] if parent is not None else 0)
        world.append(w)
    # (центр, размер, {сустав: вес}, материал)
    parts = [
        ((0, 1.2, 0), (0.5, 0.6, 0.3), None, 1),          # торс: низ смешан с тазом
        ((0, 1.65, 0), (0.3, 0.3, 0.3), {2: 1.0}, 0),      # голова
        ((-0.35, 1.3, 0), (0.14, 0.6, 0.14), {3: 1.0}, 1),
        ((0.35, 1.3, 0), (0.14, 0.6, 0.14), {4: 1.0}, 1),
        ((-0.12, 0.45, 0), (0.16, 0.9, 0.16), {5: 1.0}, 0),
        ((0.12, 0.45, 0), (0.16, 0.9, 0.16), {6: 1.0}, 0),
    ]
    prims = []
    all_pos, all_uv, all_idx, all_j, all_w = [], [], {0: [], 1: []}, [], []
    for center, size, weights, mat in parts:
        pos, uv, idx = box(center, size)
        n = len(pos)
        j = np.zeros((n, 4), "<u2")
        w = np.zeros((n, 4), "<f4")
        for i in range(n):
            if weights is None:  # торс: нижняя грань — таз 0.7 / торс 0.3, остальное торс
                if pos[i][1] < 0.95:
                    j[i] = (0, 1, 0, 0)
                    w[i] = (0.7, 0.3, 0, 0)
                else:
                    j[i] = (1, 0, 0, 0)
                    w[i] = (1, 0, 0, 0)
            else:
                (jj, ww), = weights.items()
                j[i] = (jj, 0, 0, 0)
                w[i] = (ww, 0, 0, 0)
        prims.append((pos, uv, idx, j, w, mat))
    primitives = []
    for pos, uv, idx, j, w, mat in prims:
        primitives.append({
            "attributes": {"POSITION": b.accessor(pos, "VEC3", 5126, minmax=True),
                           "TEXCOORD_0": b.accessor(uv, "VEC2", 5126),
                           "JOINTS_0": b.accessor(j, "VEC4", 5123),
                           "WEIGHTS_0": b.accessor(w, "VEC4", 5126)},
            "indices": b.accessor(idx, "SCALAR", 5123), "material": mat})
    b.meshes.append({"name": "Body", "primitives": primitives})
    spos, suv, sidx = box((0.35, 0.95, 0.25), (0.06, 0.06, 0.5))  # меч в руке, без скина
    b.meshes.append({"name": "Sword", "primitives": [{
        "attributes": {"POSITION": b.accessor(spos, "VEC3", 5126, minmax=True), "TEXCOORD_0": b.accessor(suv, "VEC2", 5126)},
        "indices": b.accessor(sidx, "SCALAR", 5123), "material": 0}]})

    # узлы: сначала суставы (номера 0..6), потом остальное
    arm_t, arm_q = (1.5, 0.2, -2.0), quat((0, 1, 0), 30)  # положение и поворот объектов Armature и Body (blender_like)
    ids = []
    if shift:
        b.node("Dummy")
    for name, parent, t in joints:
        ids.append(b.node(name, t=t))
    for i, (name, parent, t) in enumerate(joints):
        if parent is not None:
            b.nodes[ids[parent]].setdefault("children", []).append(ids[i])
    # меч: ребёнок кости armR. Геометрия меча нарисована в мировых координатах, поэтому узлу даём обратный перенос
    # мировой позиции кости: в покое меч оказывается там, где нарисован, а при движении руки едет вместе с ней.
    if not no_mesh:
        sword = b.node("Sword", t=tuple(-w for w in world[4]), mesh=1)
        b.nodes[ids[4]].setdefault("children", []).append(sword)
    if blender_like:
        M = trs4(arm_t, arm_q)
        ibms = [glb_matrix(np.linalg.inv(M @ trs4(w, (0, 0, 0, 1))) @ M) for w in world]
    else:
        ibms = [translation_matrix_inv(w) for w in world]
    b.skins.append({"name": "Armature", "joints": ids, "skeleton": ids[0],
                    "inverseBindMatrices": b.accessor(np.array(ibms, "<f4"), "MAT4", 5126)})
    if blender_like:
        body = b.node("Body", t=arm_t, r=arm_q, mesh=0, skin=0) if not no_mesh else None
        arm = b.node("Armature", t=arm_t, r=arm_q, children=[ids[0]])
    else:
        body = b.node("Body", mesh=0, skin=0) if not no_mesh else None
        arm = b.node("Armature", children=[ids[0]])
    b.scene_roots = [arm] if body is None else [arm, body]

    J = ids

    def add(name, channels):
        if anims is None or name in anims:
            b.animation((rename or {}).get(name, name), channels)
    fps_keys = lambda dur, n: [dur * k / (n - 1) for k in range(n)]
    # walk 0.8 c: ноги и руки качаются, таз подпрыгивает
    t = [0, 0.2, 0.4, 0.6, 0.8]
    add("walk", [
        (J[5], "rotation", "LINEAR", t, [quat((1, 0, 0), a) for a in (0, 30, 0, -30, 0)]),
        (J[6], "rotation", "LINEAR", t, [quat((1, 0, 0), a) for a in (0, -30, 0, 30, 0)]),
        (J[3], "rotation", "LINEAR", t, [quat((1, 0, 0), a) for a in (0, -25, 0, 25, 0)]),
        (J[4], "rotation", "LINEAR", t, [quat((1, 0, 0), a) for a in (0, 25, 0, -25, 0)]),
        (J[0], "translation", "LINEAR", t, [(0, y, 0) for y in (0.9, 0.93, 0.9, 0.93, 0.9)]),
    ])
    # idle 1.6 c: имя как у Blender (Armature|Idle); торс — CUBICSPLINE, голова — STEP
    ti = [0, 0.8, 1.6]
    qs = [quat((1, 0, 0), a) for a in (0, 4, 0)]
    cubic = []
    for q in qs:  # (вход-касательная, значение, выход-касательная)
        cubic += [(0, 0, 0, 0), q, (0, 0, 0, 0)]
    add("Armature|Idle", [
        (J[1], "rotation", "CUBICSPLINE", ti, cubic),
        (J[2], "rotation", "STEP", ti, [quat((0, 1, 0), a) for a in (0, 12, 0)]),
    ])
    # death 1 c: падает назад
    td = [0, 0.5, 1.0]
    add("death", [
        (J[0], "rotation", "LINEAR", td, [quat((1, 0, 0), a) for a in (0, -50, -90)]),
        (J[0], "translation", "LINEAR", td, [(0, 0.9, 0), (0, 0.6, -0.3), (0, 0.25, -0.6)]),
    ])
    # attack 0.9 c: взмах правой рукой (с мечом)
    ta = [0, 0.3, 0.6, 0.9]
    add("attack", [
        (J[4], "rotation", "LINEAR", ta, [quat((1, 0, 0), a) for a in (0, -100, -40, 0)]),
        (J[1], "rotation", "LINEAR", ta, [quat((0, 1, 0), a) for a in (0, -20, 10, 0)]),
    ])
    b.write(path)



# ---------- chain: много костей и кадров (предел 42 костей, время конвертации) ----------

def make_chain(path, bones, segments=8, keys=90, joints=None):
    """Цепочка из bones костей вдоль оси Y: каждая — коробка; анимация — волна поворотов (keys ключей, 3 с).

    joints < bones — эталон для автослияния: настоящих костей joints, а коробки остальных привязаны к последней
    из них (именно так конвертер сливает листья в предка): по такой модели проверяют позы после слияния."""
    joints = bones if joints is None else joints
    b = Builder()
    b.materials = [{"name": "m", "pbrMetallicRoughness": {"baseColorFactor": [0.2, 0.6, 0.9, 1.0]}}]
    step = 0.1
    ids, world = [], []
    for i in range(joints):
        ids.append(b.node("bone%d" % i, t=(0, step if i else 0.0, 0)))
        world.append((0, i * step, 0))
        if i:
            b.nodes[ids[i - 1]].setdefault("children", []).append(ids[i])
    prims_pos, prims_j, prims_w, prims_uv, prims_idx = [], [], [], [], []
    base = 0
    for i in range(bones):
        pos, uv, idx = box((0, i * step + step / 2, 0), (0.2, step, 0.2))
        n = len(pos)
        prims_pos.append(pos)
        prims_uv.append(uv)
        j = np.zeros((n, 4), "<u2")
        j[:, 0] = min(i, joints - 1)
        w = np.zeros((n, 4), "<f4")
        w[:, 0] = 1.0
        prims_j.append(j)
        prims_w.append(w)
        prims_idx.append(idx.astype("<u4") + base)
        base += n
    pos = np.concatenate(prims_pos)
    b.meshes.append({"name": "Chain", "primitives": [{
        "attributes": {"POSITION": b.accessor(pos, "VEC3", 5126, minmax=True),
                       "TEXCOORD_0": b.accessor(np.concatenate(prims_uv), "VEC2", 5126),
                       "JOINTS_0": b.accessor(np.concatenate(prims_j), "VEC4", 5123),
                       "WEIGHTS_0": b.accessor(np.concatenate(prims_w), "VEC4", 5126)},
        "indices": b.accessor(np.concatenate(prims_idx), "SCALAR", 5125), "material": 0}]})
    b.skins.append({"name": "Armature", "joints": ids, "skeleton": ids[0],
                    "inverseBindMatrices": b.accessor(np.array([translation_matrix_inv(w) for w in world], "<f4"), "MAT4", 5126)})
    body = b.node("Body", mesh=0, skin=0)
    arm = b.node("Armature", children=[ids[0]])
    b.scene_roots = [arm, body]
    times = [3.0 * k / (keys - 1) for k in range(keys)]
    chans = []
    for i, node in enumerate(ids):
        chans.append((node, "rotation", "LINEAR", times,
                      [quat((0, 0, 1), 20 * math.sin(2 * math.pi * k / (keys - 1) + i * 0.4)) for k in range(keys)]))
    b.animation("wave", chans)
    b.write(path)


# ---------- parts: много жёстких анимированных частей без скина ----------

def make_parts(path, count):
    """count отдельных коробок, каждая со своей анимацией (вращение): жёсткие детали сливать нельзя — конвертер обязан отказать."""
    b = Builder()
    b.materials = [{"name": "m", "pbrMetallicRoughness": {"baseColorFactor": [0.9, 0.5, 0.2, 1.0]}}]
    pos, uv, idx = box((0, 0, 0), (0.2, 0.2, 0.2))
    b.meshes.append({"name": "Box", "primitives": [{
        "attributes": {"POSITION": b.accessor(pos, "VEC3", 5126, minmax=True), "TEXCOORD_0": b.accessor(uv, "VEC2", 5126)},
        "indices": b.accessor(idx.astype("<u4"), "SCALAR", 5125), "material": 0}]})
    ids = [b.node("part%d" % i, mesh=0, t=(i * 0.3, 0, 0)) for i in range(count)]
    b.scene_roots = ids
    times = [0.0, 1.0, 2.0]
    b.animation("spin", [(n, "rotation", "LINEAR", times, [quat((0, 1, 0), 0), quat((0, 1, 0), 180), quat((0, 1, 0), 359)]) for n in ids])
    b.write(path)


# ---------- bigtex: одна картинка больше предела (раньше предел при одной картинке не действовал) ----------

def make_bigtex(path, side=4224):
    """Коробка с ОДНОЙ текстурой side x side (> 4096): конвертер обязан ужать её до предела, а не отдать как есть."""
    b = Builder()
    img = np.zeros((side, side, 4), np.uint8)
    img[..., 0] = 200
    img[..., 1] = 120
    img[..., 3] = 255
    tex = b.png(img)
    b.materials = [{"name": "big", "pbrMetallicRoughness": {"baseColorTexture": {"index": tex}}}]
    pos, uv, idx = box((0, 0, 0), (1, 1, 1))
    b.meshes.append({"name": "Box", "primitives": [{
        "attributes": {"POSITION": b.accessor(pos, "VEC3", 5126, minmax=True), "TEXCOORD_0": b.accessor(uv, "VEC2", 5126)},
        "indices": b.accessor(idx.astype("<u4"), "SCALAR", 5125), "material": 0}]})
    b.scene_roots = [b.node("Box", mesh=0)]
    b.write(path)


# ---------- walker: так Blender пишет цикл ходьбы ----------

def make_walker(path):
    """Тело и качающаяся «рука» (жёсткие узлы). Ключи как у настоящей ходьбы из Blender (24 к/с, scene start 0):
      walk   — кадры 1..32: ключи в t = 1/24 .. 32/24, БЕЗ замыкающего ключа (кадр 33 — снова кадр 1) + канал-константа
               с ключами в 0 и в конце (Blender пишет такие у неподвижных костей). Конвертер обязан начать клип с ПЕРВОГО
               настоящего ключа (не с 0: иначе 1-2 одинаковых кадра в начале) и замкнуть цикл по периоду: 40 кадров при 30 к/с;
      idle   — 24 ключа (1.0 с), тоже без замыкающего: 30 кадров;
      attack — 10 ключей, одноразовый (не цикл): 13 кадров, держит последнюю позу."""
    b = Builder()
    b.materials = [{"name": "m", "pbrMetallicRoughness": {"baseColorFactor": [0.9, 0.5, 0.2, 1.0]}}]

    def mesh(name, center, size):
        pos, uv, idx = box(center, size)
        b.meshes.append({"name": name, "primitives": [{
            "attributes": {"POSITION": b.accessor(pos, "VEC3", 5126, minmax=True), "TEXCOORD_0": b.accessor(uv, "VEC2", 5126)},
            "indices": b.accessor(idx.astype("<u4"), "SCALAR", 5125), "material": 0}]})
        return len(b.meshes) - 1

    arm = b.node("arm", t=(0.5, 1.5, 0), mesh=mesh("Arm", (0, -0.5, 0), (0.3, 1.0, 0.3)))
    body = b.node("body", mesh=mesh("Body", (0, 1.0, 0), (0.8, 1.2, 0.4)), children=[arm])
    b.scene_roots = [body]
    fps = 24.0
    end = 32 / fps
    walk_t = [i / fps for i in range(1, 33)]
    swing = [quat((1, 0, 0), 40 * math.sin(2 * math.pi * (i - 1) / 32)) for i in range(1, 33)]
    b.animation("walk", [(arm, "rotation", "LINEAR", walk_t, swing),
                         (body, "translation", "LINEAR", [0.0, end], [(0, 0, 0), (0, 0, 0)])])
    idle_t = [i / fps for i in range(1, 25)]
    bob = [(0, 0.05 * math.sin(2 * math.pi * (i - 1) / 24), 0) for i in range(1, 25)]
    b.animation("idle", [(body, "translation", "LINEAR", idle_t, bob)])
    att_t = [i / fps for i in range(1, 11)]
    att = [quat((1, 0, 0), -80 * (i - 1) / 9) for i in range(1, 11)]
    b.animation("attack", [(arm, "rotation", "LINEAR", att_t, att)])
    b.write(path)


# ---------- walker_closed: ходьба с замыкающим ключом и (по желанию) запечённым движением вперёд ----------

def make_walker_closed(path, drift):
    """Как Mixamo/Blender пишут ходьбу с «root motion»: ключи 0..32 при 24 к/с, последний ключ = первому по повороту, а тело
    за цикл уходит вперёд на drift метров (сдвиг узла body растёт по прямой: drift * i / 32; вперёд у игры — −Y, у glTF это +Z).
    drift = 0 — тот же клип «на месте»: после удаления сноса оба файла обязаны дать одни и те же кадры."""
    b = Builder()
    b.materials = [{"name": "m", "pbrMetallicRoughness": {"baseColorFactor": [0.9, 0.5, 0.2, 1.0]}}]

    def mesh(name, center, size):
        pos, uv, idx = box(center, size)
        b.meshes.append({"name": name, "primitives": [{
            "attributes": {"POSITION": b.accessor(pos, "VEC3", 5126, minmax=True), "TEXCOORD_0": b.accessor(uv, "VEC2", 5126)},
            "indices": b.accessor(idx.astype("<u4"), "SCALAR", 5125), "material": 0}]})
        return len(b.meshes) - 1

    arm = b.node("arm", t=(0.5, 1.5, 0), mesh=mesh("Arm", (0, -0.5, 0), (0.3, 1.0, 0.3)))
    body = b.node("body", mesh=mesh("Body", (0, 1.0, 0), (0.8, 1.2, 0.4)), children=[arm])
    b.scene_roots = [body]
    keys = list(range(0, 33))
    t = [i / 24.0 for i in keys]
    b.animation("walk", [
        (arm, "rotation", "LINEAR", t, [quat((1, 0, 0), 40 * math.sin(2 * math.pi * i / 32)) for i in keys]),
        (body, "translation", "LINEAR", t, [(0, 0.03 * math.sin(4 * math.pi * i / 32), drift * i / 32) for i in keys]),  # подпрыгивание + снос
    ])
    b.write(path)


# ---------- scale_probe: канал Scale в анимации ----------

def make_scale_probe(path, factor):
    """Коробка с анимацией масштаба 1 -> factor. Blender с «Always Sample Animations» пишет канал Scale у каждого объекта,
    даже когда он всегда 1,1,1 (factor = 1.0): доктор моделей не должен на это ругаться, а на настоящий сквош (1.5) — должен."""
    b = Builder()
    b.materials = [{"name": "m", "pbrMetallicRoughness": {"baseColorFactor": [0.9, 0.5, 0.2, 1.0]}}]
    pos, uv, idx = box((0, 0, 0), (1, 1, 1))
    b.meshes.append({"name": "Box", "primitives": [{
        "attributes": {"POSITION": b.accessor(pos, "VEC3", 5126, minmax=True), "TEXCOORD_0": b.accessor(uv, "VEC2", 5126)},
        "indices": b.accessor(idx.astype("<u4"), "SCALAR", 5125), "material": 0}]})
    n = b.node("Box", mesh=0)
    b.scene_roots = [n]
    b.animation("pulse", [(n, "scale", "LINEAR", [0.0, 1.0], [(1, 1, 1), (factor, factor, factor)])])
    b.write(path)


# ---------- mill ----------

def make_mill(path):
    b = Builder()
    tex = b.png(checker_png(alpha_top=False))
    b.materials = [{"name": "wood", "pbrMetallicRoughness": {"baseColorTexture": {"index": tex}}}]

    def mesh(name, parts):
        prims = []
        for center, size in parts:
            pos, uv, idx = box(center, size)
            prims.append({"attributes": {"POSITION": b.accessor(pos, "VEC3", 5126, minmax=True), "TEXCOORD_0": b.accessor(uv, "VEC2", 5126)},
                          "indices": b.accessor(idx, "SCALAR", 5123), "material": 0})
        b.meshes.append({"name": name, "primitives": prims})
        return len(b.meshes) - 1

    house = b.node("house", mesh=mesh("House", [((0, 1.5, 0), (4, 3, 4))]))
    blades = b.node("blades", mesh=mesh("Blades", [((0, 0, 0), (3.0, 0.25, 0.06)), ((0, 0, 0), (0.25, 3.0, 0.06))]))
    anim = b.node("anim", t=(0, 3.2, 2.1), children=[blades])
    b.scene_roots = [house, anim]
    t = [0, 0.5, 1.0, 1.5, 2.0]
    b.animation("Action", [(anim, "rotation", "LINEAR", t, [quat((0, 0, 1), a) for a in (0, 90, 180, 270, 360)])])
    b.write(path)


if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else "."
    os.makedirs(out, exist_ok=True)
    make_puppet(os.path.join(out, "puppet.glb"))
    make_puppet(os.path.join(out, "puppet_bl.glb"), blender_like=True)
    make_mill(os.path.join(out, "mill.glb"))
    make_chain(os.path.join(out, "chain42.glb"), 42)
    make_chain(os.path.join(out, "chain43.glb"), 43)
    make_chain(os.path.join(out, "chain60.glb"), 60)
    make_chain(os.path.join(out, "chain60_ref.glb"), 60, joints=42)
    make_parts(os.path.join(out, "parts43.glb"), 43)
    make_bigtex(os.path.join(out, "bigtex.glb"))
    make_walker(os.path.join(out, "walker.glb"))
    make_walker_closed(os.path.join(out, "walker_flat.glb"), 0.0)
    make_walker_closed(os.path.join(out, "walker_drift.glb"), 2.0)
    make_puppet(os.path.join(out, "puppet_rig.glb"), anims=[])  # персонаж без анимаций
    make_puppet(os.path.join(out, "puppet_walkfile.glb"), anims=["walk"], no_mesh=True, shift=True)  # только ходьба, узлы съехали
    make_puppet(os.path.join(out, "puppet_named.glb"), rename={"walk": "Running", "Armature|Idle": "Standing_Idle", "death": "Dying", "attack": "Slash 01"})
    make_scale_probe(os.path.join(out, "scale_flat.glb"), 1.0)
    make_scale_probe(os.path.join(out, "scale_squash.glb"), 1.5)
    print("written to", out)
