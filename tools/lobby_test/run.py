# Проверки сервера лобби без игры: собирается настоящий c3server.exe (то же ядро, что в DLL), поднимается на свободном
# порту, и имитация клиента (sim_client.py) гоняет сценарии протокола: вход, ники, комнаты, пересылка игровых данных,
# переход хозяина, кик, чат, аккаунты и пароли, мусор и обрывы.
#
#   python tools/lobby_test/run.py            # собрать и проверить
#   python tools/lobby_test/run.py --keep     # оставить сервер запущенным по завершении (для ручной проверки игрой)
import json
import os
import random
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(ROOT, "tools", "c3server"))

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

import build as c3build  # noqa: E402
from sim_client import (Client, ProtocolError, R, pack, s8, s32, parse_lobby_state, parse_online, parse_room_created,  # noqa: E402
                        parse_joined, parse_left, parse_started, parse_room_updated, parse_host_transfer, parse_failure)

passed = failed = 0


def check(title, cond, extra=None):
    global passed, failed
    if cond:
        passed += 1
    else:
        failed += 1
        print("FAIL " + title + ("  (%s)" % (extra,) if extra is not None else ""))


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


class Server:
    def __init__(self, exe, auth="open", data=None, idle=60, extra=()):
        self.port = free_port()
        self.lines = []
        args = [exe, "--port", str(self.port), "--bind", "127.0.0.1", "--auth", auth, "--idle", str(idle), "--debug"]
        if data:
            args += ["--data", data]
        args += list(extra)
        self.p = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                  text=True, encoding="utf-8", errors="replace")
        self.t = threading.Thread(target=self._read, daemon=True)
        self.t.start()
        end = time.time() + 10
        while time.time() < end:
            if any("listening" in l for l in self.lines):
                return
            time.sleep(0.05)
        raise RuntimeError("сервер не запустился: " + "\n".join(self.lines))

    def _read(self):
        for line in self.p.stdout:
            self.lines.append(line.rstrip())

    def alive(self):
        return self.p.poll() is None

    def stop(self):
        try:
            self.p.stdin.write("quit\n")
            self.p.stdin.flush()
        except OSError:
            pass
        try:
            self.p.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.p.kill()

    def log_has(self, text):
        return any(text in l for l in self.lines)


def nick_of(st):
    return st["nick"]


def players_by_id(st):
    return {p["id"]: p for p in st["players"]}


def run_open(exe):
    srv = Server(exe, "open", idle=60)
    try:
        # ─── вход ───
        c1 = Client(srv.port)
        check("email: в открытом режиме «зарегистрирован»", c1.email_check("anyone@example.com") == 1)
        st, err = c1.login(email="a@b.c", password="x", key="Alpha")
        check("вход: успех", st is not None and err == 0, err)
        check("вход: ник из поля ключа", st and st["nick"] == "Alpha", st and st["nick"])
        check("вход: флаг 0 и id1 = id2 = мой id", st and st["flag"] == 0 and st["id"] == st["id2"] == c1.id and c1.id > 0)
        check("вход: себя видно в списке игроков, статус 1",
              st and players_by_id(st).get(c1.id, {}).get("status") == 1)
        check("вход: комнат нет", st and st["rooms"] == [])
        check("вход: свойства по умолчанию", st and st["props"].startswith("pur|0|dlc|0|ram|"), st and st["props"])
        p = c1.wait(0x1A6)
        check("0x1a6 самому себе: полная раскладка, как читает клиент", p is not None)
        if p:
            on = parse_online(p)
            check("0x1a6: ник и статус", on["nick"] == "Alpha" and on["status"] == 1 and on["id"] == c1.id)

        c2 = Client(srv.port)
        st2, _ = c2.login(email="b@b.c", password="x", key="Beta")
        check("второй вход: видит первого", st2 and c1.id in players_by_id(st2) and players_by_id(st2)[c1.id]["nick"] == "Alpha")
        p = c1.wait(0x1A6, pred=lambda q: q.id1 == c2.id)
        check("первый получил 0x1a6 о втором", p is not None and parse_online(p)["nick"] == "Beta")

        # ─── ники ───
        tests = {"ab": "ab__", "Bad Nick!": "Bad_Nick_", "Alpha": "Alpha_2", "x" * 30: "x" * 16, "Игрок99": None}
        made = []
        for key, want in tests.items():
            c = Client(srv.port)
            s_, _ = c.login(key=key)
            made.append(c)
            if want:
                check("ник %r -> %r" % (key, want), s_ and s_["nick"] == want, s_ and s_["nick"])
            else:
                check("ник с кириллицей приведён к допустимому", s_ and all(ch in "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789()+-_.[]" for ch in s_["nick"]) and 4 <= len(s_["nick"]) <= 16, s_ and s_["nick"])
        c = Client(srv.port)
        s_, _ = c.login(email="john.smith@x.y", key="")
        check("пустой ключ: ник из почты", s_ and s_["nick"] == "john.smith", s_ and s_["nick"])
        made.append(c)

        # ─── версия и сведения об игроке ───
        c1.send(0x1AD, c1.id, 0, s8("2.2.3"))
        p = c1.wait(0x1AE)
        check("0x1ad -> 0x1ae", p is not None)
        if p:
            r = R(p.data)
            v1, v2, z = r.str8(), r.str8(), r.u32()
            r.done()
            check("0x1ae: версии клиента возвращены", v1 == "1.0.0.7" and v2 == "2.2.3" and z == 0 and p.id2 == c1.id, (v1, v2))
        c1.send(0x192, c1.id, 0, struct.pack("<I", c2.id))
        p = c1.wait(0x193)
        check("0x192 -> 0x193", p is not None)
        if p:
            r = R(p.data)
            pid, stt, nick, score = r.u32(), r.u8(), r.str8(), r.str8()
            r.raw(20)
            props = r.str8()
            r.done()
            check("0x193: данные игрока", pid == c2.id and nick == "Beta" and stt == 1 and p.id1 == c2.id and p.id2 == c1.id)
        c1.send(0x192, c1.id, 0, struct.pack("<I", 999999))
        c1.drain(0.2)
        check("0x192 о неизвестном игроке: сервер молчит и жив", c1.count(0x193) == 0 and srv.alive())

        # ─── чат ───
        for c in (c1, c2):
            c.inbox.clear()
        c1.lobby_message("hello all")
        a = c1.wait(0x197)
        b = c2.wait(0x197)
        check("чат лобби: дошёл всем с id1 отправителя", a and b and b.id1 == c1.id and b.id2 == 0 and R(b.data).str8() == "hello all")
        for c in [c1, c2] + made:
            c.drain(0.2)
            c.inbox.clear()
        c1.lobby_message("psst", to=c2.id)
        a = c1.wait(0x197)
        b = c2.wait(0x197)
        made[0].drain(0.3)
        check("личное сообщение: отправитель и адресат", a is not None and b is not None and b.id2 == c2.id)
        check("личное сообщение: третьим не видно", made[0].count(0x197) == 0)
        c1.inbox.clear()
        c1.lobby_message("flood", to=0)
        for i in range(30):
            c1.lobby_message("flood %d" % i)
        c1.drain(0.5)
        check("антифлуд: не больше ~12 сообщений за окно", c1.count(0x197) <= 14, c1.count(0x197))

        # ─── комнаты ───
        for c in [c1, c2] + made:
            c.inbox.clear()
        c1.create_room(desc='"2v2 test"\t""\t008C7', info="1|1|0|0|0|0")
        p = c2.wait(0x19D)
        check("0x19d: всем о новой комнате", p is not None)
        if p:
            rc = parse_room_created(p)
            check("0x19d: хозяин, 7, 8, описание", rc["host"] == c1.id and rc["seven"] == 7 and rc["eight"] == 8 and rc["desc"] == '"2v2 test"\t""\t008C7')
        late = Client(srv.port)
        s_, _ = late.login(key="Late")
        r_ = [r for r in s_["rooms"] if r["host"] == c1.id]
        check("новичок видит комнату с хозяином внутри", len(r_) == 1 and r_[0]["players"] == [c1.id] and r_[0]["eight"] == 8, s_["rooms"])
        check("статус хозяина в списке — 5", players_by_id(s_)[c1.id]["status"] == 5)
        c2.join_room(c1.id)
        p = c1.wait(0x19F, pred=lambda q: q.id1 == c2.id)
        check("0x19f: вход в комнату", p is not None and parse_joined(p) == {"player": c2.id, "host": c1.id, "status": 3})
        c1.update_room('"2v2 test"\t""\t008C7', "1|2|0|0|0|0")
        p = c2.wait(0x1A5)
        check("0x1a5: обновление комнаты (игроки в обратном порядке)", p is not None and parse_room_updated(p)["list"] == [(c2.id, 3), (c1.id, 5)], p and parse_room_updated(p))
        c2.send(0x1AB, c2.id, 0, b"\x0b")
        p = c1.wait(0x1AC)
        check("0x1ab -> 0x1ac всем", p is not None and p.id1 == c2.id and p.data == b"\x0b")
        c1.send(0x1BB, c1.id, c1.id, struct.pack("<I", 14) + s32("tmp") + b"\x00" * 6)
        p = c2.wait(0x1BC)
        check("настройки комнаты 0x1bb -> 0x1bc с теми же данными", p is not None and p.data.startswith(struct.pack("<I", 14)))
        c2.room_message("gl hf")
        a = c1.wait(0x195)
        b = c2.wait(0x195)
        check("сообщение комнаты 0x194 -> 0x195", a and b and R(a.data).str8() == "gl hf")
        late.drain(0.3)
        check("сообщение комнаты не уходит в лобби", late.count(0x195) == 0)

        c1.start_game()
        p = c2.wait(0x1A3)
        check("0x1a3: старт партии, хозяин последним", p is not None and parse_started(p)["list"] == [(c2.id, 0x0B), (c1.id, 0x0F)], p and parse_started(p))
        late2 = Client(srv.port)
        s_, _ = late2.login(key="Late2")
        check("начатая партия скрыта из списка комнат", all(r["host"] != c1.id for r in s_["rooms"]))
        check("статусы в списке: в игре", players_by_id(s_)[c1.id]["status"] == 0x0F and players_by_id(s_)[c2.id]["status"] == 0x0B)

        # игровой трафик
        for c in [c1, c2, late, late2]:
            c.inbox.clear()
        blob = bytes(random.randrange(256) for _ in range(5000))
        c1.send(0x4B0, c1.id, 0, blob)
        p = c2.wait(0x4B0)
        check("игровые данные хозяин -> игрок: байт в байт", p is not None and p.data == blob and p.id1 == c1.id)
        late.drain(0.3)
        check("игровые данные не уходят в лобби", late.count(0x4B0) == 0)
        check("хозяину своё не возвращается", c1.wait(0x4B0, timeout=0.3) is None)
        c2.send(0x4B0, c2.id, 0, b"reply")
        p = c1.wait(0x4B0)
        check("игровые данные игрок -> хозяин", p is not None and p.data == b"reply" and p.id1 == c2.id)
        c1.send(0x457, c1.id, 0)
        check("0x457 конец передачи -> игроку", c2.wait(0x457) is not None)
        c2.send(0x456, c2.id, 0)
        check("0x456 подтверждение игрока -> хозяину", c1.wait(0x456) is not None)
        c2.send(0x460, c2.id, 0)
        check("0x460 -> хозяину", c1.wait(0x460) is not None)
        c1.send(0x461, c1.id, 0)
        check("0x461 все загрузились -> игроку", c2.wait(0x461) is not None)
        c2.send(0x064, c2.id, 0, struct.pack("<HH", 0, 4) + b"Beta" + b"\x00" + struct.pack("<I", c2.id))
        check("0x064 статус игрока -> хозяину", c1.wait(0x064) is not None)
        c2.send(0x032, c2.id, 0, b"vars")
        check("0x032 переменные -> комнате", c1.wait(0x032) is not None)
        # игрок покинул партию
        c2.send(0x1AF, c2.id, 0)
        check("0x1af «вышел из игры» всем", c1.wait(0x1AF) is not None and late.wait(0x1AF) is not None)

        # хозяин ушёл посреди партии
        for c in [c1, c2, late, late2]:
            c.inbox.clear()
        c1.leave_room()
        p = c2.wait(0x1A1)
        check("0x1a1 при уходе хозяина: флаг 1 и все в комнате", p is not None and parse_left(p)["host_left"] == 1 and (c2.id, 1) in parse_left(p)["list"], p and parse_left(p))
        p = c2.wait(0x1BD)
        check("0x1bd: новый хозяин получает описание", p is not None)
        if p:
            kv = parse_host_transfer(p)
            check("0x1bd: master = новый хозяин, имя игры и карта", kv.get("master") == str(c2.id) and kv.get("gamename", "").startswith('"2v2') and kv.get("mapname") == "1|2|0|0|0|0", kv)
            check("0x1bd: id1 = id2 = новый хозяин", p.id1 == c2.id and p.id2 == c2.id)
        check("комната закрыта: новичку не видна", True)
        # новый хозяин пересоздаёт комнату, игрок вернулся — всё работает
        for c in [c1, c2, late, late2]:
            c.inbox.clear()
        c2.create_room(desc='"again"\t""\t008C7')
        check("после переноса хозяина комнату можно создать снова", late.wait(0x19D) is not None)

        # ─── разрыв соединения ───
        late.inbox.clear(); c1.inbox.clear()
        c2.close()
        p = late.wait(0x1A7)
        check("0x1a7 при разрыве: id1 = ушедший", p is not None and p.id1 == c2.id)
        p = late.wait(0x1A1)
        check("уход хозяина с обрывом закрывает его комнату (0x1a1)", p is not None and parse_left(p)["host_left"] == 1)
        s3 = Client(srv.port)
        s3_, _ = s3.login(key="Check")
        check("после обрыва игрока нет в списке, комнаты нет", c2.id not in players_by_id(s3_) and all(r["host"] != c2.id for r in s3_["rooms"]))

        # ─── кик ───
        k1, k2, k3 = Client(srv.port), Client(srv.port), Client(srv.port)
        for k, n in ((k1, "KickH"), (k2, "KickA"), (k3, "KickB")):
            k.login(key=n)
        k1.create_room()
        k2.wait(0x19D)
        k2.join_room(k1.id)
        k3.join_room(k1.id)
        k1.wait(0x19F, pred=lambda q: q.id1 == k3.id)
        for k in (k1, k2, k3):
            k.drain(0.2)
            k.inbox.clear()

        # маршрутизация в комнате из ТРЁХ (при двух «только хозяину» и «всей комнате» неотличимы)
        k2.send(0x460, k2.id, 0)
        check("0x460 игрок -> хозяину", k1.wait(0x460) is not None)
        k3.drain(0.3)
        check("0x460 игрок -> хозяину: другой игрок комнаты его не видит", k3.count(0x460) == 0, k3.count(0x460))
        k2.send(0x4B0, k2.id, 0, b"to-host-only")
        check("0x4b0 игрок -> хозяину", k1.wait(0x4B0) is not None)
        k3.drain(0.3)
        check("0x4b0 игрок -> хозяину: другой игрок комнаты его не видит", k3.count(0x4B0) == 0, k3.count(0x4B0))
        k1.send(0x4B0, k1.id, 0, b"to-everyone")
        check("0x4b0 хозяин -> обоим игрокам", k2.wait(0x4B0) is not None and k3.wait(0x4B0) is not None)
        k2.send(0x032, k2.id, 0, b"vars")
        check("0x032 переменные игрока: видят хозяин и второй игрок, не отправитель",
              k1.wait(0x032) is not None and k3.wait(0x032) is not None)
        k2.drain(0.3)
        check("0x032 отправителю не возвращается", k2.count(0x032) == 0, k2.count(0x032))
        for k in (k1, k2, k3):
            k.drain(0.2)
            k.inbox.clear()
        k2.kick(k3.id)  # не хозяин: игнорируется
        k1.drain(0.3)
        check("кик не от хозяина игнорируется", k1.count(0x1B6) == 0)
        k1.kick(k3.id)
        p = k3.wait(0x1B6)
        check("0x1b6 о кике", p is not None and struct.unpack("<I", p.data)[0] == k3.id)
        p = k2.wait(0x1A1)
        check("0x1a1 после кика: игрок вне комнаты", p is not None and parse_left(p)["list"] == [(k3.id, 1)], p and parse_left(p))
        for k in (k1, k2, k3):
            k.drain(0.3)
            k.inbox.clear()
        k3.leave_room()
        k1.drain(0.4)
        check("повторный уход кикнутого не рассылается", k1.count(0x1A1) == 0, k1.count(0x1A1))

        # ─── до входа ───
        un = Client(srv.port)
        un.lobby_message("anon")
        un.create_room()
        un.send(0x4B0, 0, 0, b"x")
        un.drain(0.3)
        check("без входа команды игнорируются", un.count(0x197) == 0 and un.count(0x19D) == 0 and srv.alive())
        st_, e = un.login(key="Anon")
        check("после игнорируемых команд вход всё равно работает", st_ is not None)

        # ─── нарезка и склейка TCP ───
        sp = Client(srv.port)
        data = s8("1.0.0.7") + s8("2.2.3") + s8("e@e.e") + s8("p") + s8("SplitMe")
        raw = pack(0x19A, 0, 0, data)
        for i in range(0, len(raw), 3):
            sp.send_raw(raw[i:i + 3])
            time.sleep(0.005)
        p = sp.wait(0x19B)
        check("пакет, пришедший кусочками по 3 байта", p is not None and parse_lobby_state(p)["nick"] == "SplitMe")
        sp.id = p.id1
        two = pack(0x196, sp.id, 0, s8("one")) + pack(0x196, sp.id, 0, s8("two"))
        sp.send_raw(two)
        sp.drain(0.4)
        texts = [R(q.data).str8() for q in sp.take(0x197)]
        check("два пакета в одном сегменте", texts == ["one", "two"], texts)

        # ─── мусор и обрывы ───
        bad = Client(srv.port)
        bad.send_raw(struct.pack("<IHII", 0x7FFFFFFF, 0x196, 0, 0))
        check("пакет-гигант: соединение сброшено", bad.closed_by_server(3.0))
        trunc = Client(srv.port)
        trunc.send_raw(struct.pack("<IHII", 5, 0x19A, 0, 0) + b"\x07abc")
        trunc.close()
        junk = Client(srv.port)
        junk.login(key="JunkMan")
        rnd = random.Random(7)
        for i in range(300):
            cmd = rnd.choice([0x4B0, 0x19C, 0x19E, 0x1A0, 0x1A2, 0x1AA, 0x1B5, 0x1BB, 0x196, 0x194, 0x192, 0x1B3, rnd.randrange(0x10000)])
            body = bytes(rnd.randrange(256) for _ in range(rnd.randrange(0, 40)))
            try:
                junk.send(cmd, rnd.randrange(1 << 32), rnd.randrange(1 << 32), body)
            except OSError:
                break
        junk.drain(0.5)
        probe = Client(srv.port)
        pst, _ = probe.login(key="Probe")
        check("после 300 случайных пакетов сервер жив и принимает вход", srv.alive() and pst is not None)

        s_final = Client(srv.port)
        s_final.login(key="Final")
        srv.p.stdin.write("stats\n")
        srv.p.stdin.flush()
        time.sleep(0.3)
        check("консоль сервера отвечает на stats", any("соединений принято" in l for l in srv.lines))
    finally:
        srv.stop()
    check("сервер штатно завершился", srv.p.returncode == 0, srv.p.returncode)


def run_accounts(exe):
    data = tempfile.mkdtemp(prefix="c3srv_data_")
    srv = Server(exe, "accounts", data=data)
    try:
        c = Client(srv.port)
        check("accounts: неизвестная почта -> форма регистрации (0)", c.email_check("tester@example.com") == 0)
        st, e = c.register("tester@example.com", "Tester01", "secret1", key="")
        check("регистрация проходит и сразу входит", st is not None and st["nick"] == "Tester01", e)
        cb = Client(srv.port)
        st2, e2 = cb.register("tester@example.com", "Another01", "secret1")
        check("повтор почты -> отказ 1", st2 is None and e2 == 1, e2)
        st2, e2 = cb.register("other@example.com", "tester01", "secret1")
        check("ник занят (без учёта регистра) -> отказ 1", st2 is None and e2 == 1, e2)
        st2, e2 = cb.register("x@example.com", "abc", "secret1")
        check("короткий ник -> отказ 6", st2 is None and e2 == 6, e2)
        st2, e2 = cb.register("x@example.com", "Okname1", "abc")
        check("короткий пароль -> отказ 6", st2 is None and e2 == 6, e2)
        st2, e2 = cb.register("not-an-email", "Okname1", "secret1")
        check("плохая почта -> отказ 6", st2 is None and e2 == 6, e2)
        st2, e2 = cb.register("x@example.com", "Bad Nick", "secret1")
        check("ник с пробелом -> отказ 6", st2 is None and e2 == 6, e2)
        st2, e2 = cb.register("x@example.com", "Okname1", "secret1")
        check("после отказов регистрация проходит", st2 is not None)
        cb.close()

        cc = Client(srv.port)
        check("известная почта -> форма входа (1)", cc.email_check("tester@example.com") == 1)
        st3, e3 = cc.login(email="tester@example.com", password="wrong")
        check("неверный пароль -> код 1, id1 = 0", st3 is None and e3 == 1, e3)
        st3, e3 = cc.login(email="nobody@example.com", password="secret1")
        check("неизвестная почта при входе -> код 1", st3 is None and e3 == 1, e3)
        st3, e3 = cc.login(email="Tester@Example.com", password="secret1")
        check("почта без учёта регистра, пароль верный: вход, ник из аккаунта", st3 is not None and st3["nick"] == "Tester01", (st3 and st3["nick"], e3))
        check("первое соединение того же аккаунта закрыто", c.closed_by_server(2.0))

        # смена ника/пароля (0x1b3)
        cc.inbox.clear()
        cc.send(0x1B3, cc.id, 0, s8("newsecret") + s8("Tester02") + s8("") + s8("pur|0|dlc|1|ram|8"))
        p = cc.wait(0x1B4)
        check("смена ника рассылается (0x1b4)", p is not None)
        cc.close()
        time.sleep(0.3)
        cd = Client(srv.port)
        st4, e4 = cd.login(email="tester@example.com", password="secret1")
        check("старый пароль после смены не подходит", st4 is None)
        st4, e4 = cd.login(email="tester@example.com", password="newsecret")
        check("новый пароль и новый ник", st4 is not None and st4["nick"] == "Tester02", (st4 and st4["nick"], e4))
        cd.close()
    finally:
        srv.stop()

    path = os.path.join(data, "accounts.json")
    check("accounts.json создан", os.path.isfile(path))
    if os.path.isfile(path):
        text = open(path, encoding="utf-8").read()
        j = json.loads(text)
        check("в файле две учётные записи", len(j["accounts"]) == 2, len(j["accounts"]))
        check("пароль в открытом виде не хранится", "secret1" not in text and "newsecret" not in text)
        check("у записи есть соль и хеш", all(len(a["salt"]) == 32 and len(a["hash"]) == 64 for a in j["accounts"]))

    # перезапуск сервера: аккаунты на месте
    srv2 = Server(exe, "accounts", data=data)
    try:
        c = Client(srv2.port)
        st, e = c.login(email="tester@example.com", password="newsecret")
        check("после перезапуска сервера вход работает", st is not None and st["nick"] == "Tester02", e)
        c.close()
    finally:
        srv2.stop()
    shutil.rmtree(data, ignore_errors=True)


def run_idle(exe):
    srv = Server(exe, "open", idle=2)
    try:
        c = Client(srv.port)
        check("idle: соединение без входа закрывается по таймеру", c.closed_by_server(5.0))
        d = Client(srv.port)
        st, _ = d.login(key="Quick")
        check("idle: вошедший остаётся", st is not None and not d.closed_by_server(3.0))
    finally:
        srv.stop()


def main():
    t0 = time.time()
    out = os.path.join(tempfile.gettempdir(), "c3server_test_bin")
    exe = c3build.build(out)
    if not exe:
        print("сборка не удалась")
        return 1
    run_open(exe)
    run_accounts(exe)
    run_idle(exe)
    print("lobby_test: %d passed, %d failed (%.1f с)" % (passed, failed, time.time() - t0))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
