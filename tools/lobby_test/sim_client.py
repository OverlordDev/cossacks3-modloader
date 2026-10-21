# Имитация клиента игры для проверки сервера лобби. Разбор ответов — строгий и повторяет порядок чтения клиентом
# (cossacks.exe 2.2.3, диспетчер TXLan): если сервер написал меньше или больше байт, чем читает клиент, будет ошибка.
import socket
import struct
import time

HEADER = 14


class ProtocolError(Exception):
    pass


class R:
    """Читатель данных пакета: как у клиента, но с проверкой выхода за границы и остатка."""

    def __init__(self, data):
        self.d = data
        self.p = 0

    def need(self, n):
        if self.p + n > len(self.d):
            raise ProtocolError("клиент читал бы за концом пакета: нужно %d, осталось %d" % (n, len(self.d) - self.p))

    def u8(self):
        self.need(1)
        v = self.d[self.p]
        self.p += 1
        return v

    def u16(self):
        self.need(2)
        v = struct.unpack_from("<H", self.d, self.p)[0]
        self.p += 2
        return v

    def u32(self):
        self.need(4)
        v = struct.unpack_from("<I", self.d, self.p)[0]
        self.p += 4
        return v

    def raw(self, n):
        self.need(n)
        v = self.d[self.p:self.p + n]
        self.p += n
        return v

    def str8(self):
        return self.raw(self.u8()).decode("latin-1")

    def str32(self):
        return self.raw(self.u32()).decode("latin-1")

    def left(self):
        return len(self.d) - self.p

    def done(self):
        if self.left():
            raise ProtocolError("в пакете лишние %d байт (клиент их не читает)" % self.left())


def pack(cmd, id1=0, id2=0, data=b""):
    return struct.pack("<IHII", len(data), cmd, id1, id2) + data


def s8(s):
    b = s.encode("utf-8") if isinstance(s, str) else s
    return bytes([len(b)]) + b


def s32(s):
    b = s.encode("utf-8") if isinstance(s, str) else s
    return struct.pack("<I", len(b)) + b


class Packet:
    def __init__(self, cmd, id1, id2, data):
        self.cmd, self.id1, self.id2, self.data = cmd, id1, id2, data

    def __repr__(self):
        return "<0x%03X id1=%d id2=%d %dB>" % (self.cmd, self.id1, self.id2, len(self.data))


# ── разборщики пакетов «сервер -> клиент» ──
def parse_lobby_state(p):
    r = R(p.data)
    out = {"id": p.id1, "id2": p.id2}
    out["flag"] = r.u8()
    out["nick"] = r.str8()
    out["score"] = r.str8()
    r.raw(20)
    out["props"] = r.str8()
    out["players"] = []
    while True:
        pid = r.u32()
        if pid == 0:
            break
        st = r.u8()
        nick = r.str8()
        score = r.str8()
        props = r.str8()
        r.raw(28)
        out["players"].append({"id": pid, "status": st, "nick": nick, "score": score, "props": props})
    out["rooms"] = []
    while True:
        host = r.u32()
        if host == 0:
            break
        eight = r.u32()
        desc = r.str8()
        info = r.str8()
        magic = r.u32()
        r.u16()
        n = r.u32()
        pl = [r.u32() for _ in range(n)]
        out["rooms"].append({"host": host, "eight": eight, "desc": desc, "info": info, "players": pl})
    r.done()
    return out


def parse_failure(p):
    r = R(p.data)
    code = r.u8()
    r.done()
    return code


def parse_online(p):
    r = R(p.data)
    out = {"id": p.id1, "nick": r.str8()}
    r.str8()
    out["props"] = r.str8()
    out["status"] = r.u8()
    r.raw(28)
    r.done()
    return out


def parse_room_created(p):
    r = R(p.data)
    out = {"host": p.id1, "seven": r.u8(), "eight": r.u32(), "desc": r.str8(), "info": r.str8(), "magic": r.u32()}
    r.u16()
    r.done()
    return out


def parse_joined(p):
    r = R(p.data)
    out = {"player": p.id1, "host": r.u32(), "status": r.u8()}
    r.done()
    return out


def parse_left(p):
    r = R(p.data)
    out = {"player": p.id1, "host_left": r.u8()}
    n = r.u32()
    out["list"] = [(r.u32(), r.u8()) for _ in range(n)]
    r.done()
    return out


def parse_started(p):
    r = R(p.data)
    n = r.u32()
    out = {"host": p.id1, "list": [(r.u32(), r.u8()) for _ in range(n)]}
    r.done()
    return out


def parse_room_updated(p):
    r = R(p.data)
    out = {"host": p.id1, "eight": r.u32(), "desc": r.str8(), "info": r.str8()}
    r.u32()
    r.u16()
    n = r.u32()
    out["list"] = [(r.u32(), r.u8()) for _ in range(n)]
    r.done()
    return out


def parse_host_transfer(p):
    r = R(p.data)
    size = r.u32()
    if size != r.left():
        raise ProtocolError("длина потока 0x1bd: заявлено %d, есть %d" % (size, r.left()))
    r.u32()
    r.u32()
    r.u8()
    n = r.u32()
    kv = {}
    for _ in range(n):
        key = r.str32()
        # значение: строка или массив (число элементов != 0 и далее пары)
        if key == "clientslist":
            arrays = r.u32()
            r.u8()
            cnt = r.u32()
            items = []
            for _ in range(cnt):
                r.str32()
                items.append(r.str32())
            r.u32()
            kv[key] = items
        else:
            kv[key] = r.str32()
            r.u32()
    r.done()
    return kv


class Client:
    def __init__(self, port, host="127.0.0.1", timeout=4.0):
        self.s = socket.create_connection((host, port), timeout=timeout)
        self.s.settimeout(timeout)
        self.buf = b""
        self.inbox = []
        self.id = 0
        self.nick = None

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass

    # ── низкий уровень ──
    def send_raw(self, b):
        self.s.sendall(b)

    def send(self, cmd, id1=0, id2=0, data=b""):
        self.s.sendall(pack(cmd, id1, id2, data))

    def _pump(self, timeout):
        self.s.settimeout(timeout)
        try:
            chunk = self.s.recv(65536)
        except socket.timeout:
            return False
        except OSError:
            return False
        if not chunk:
            raise EOFError("сервер закрыл соединение")
        self.buf += chunk
        while len(self.buf) >= HEADER:
            size, cmd, id1, id2 = struct.unpack_from("<IHII", self.buf, 0)
            if len(self.buf) < HEADER + size:
                break
            self.inbox.append(Packet(cmd, id1, id2, self.buf[HEADER:HEADER + size]))
            self.buf = self.buf[HEADER + size:]
        return True

    def wait(self, cmd, timeout=3.0, pred=None):
        end = time.time() + timeout
        while True:
            for i, p in enumerate(self.inbox):
                if p.cmd == cmd and (pred is None or pred(p)):
                    return self.inbox.pop(i)
            left = end - time.time()
            if left <= 0:
                return None
            self._pump(min(left, 0.2))

    def drain(self, timeout=0.3):
        end = time.time() + timeout
        while time.time() < end:
            self._pump(0.05)

    def take(self, cmd):
        """Все накопленные пакеты с кодом cmd (без ожидания)."""
        out = [p for p in self.inbox if p.cmd == cmd]
        self.inbox = [p for p in self.inbox if p.cmd != cmd]
        return out

    def count(self, cmd):
        return sum(1 for p in self.inbox if p.cmd == cmd)

    def closed_by_server(self, timeout=2.0):
        end = time.time() + timeout
        while time.time() < end:
            try:
                if not self._pump(0.1):
                    continue
            except EOFError:
                return True
        return False

    # ── сценарии клиента ──
    def email_check(self, email):
        self.send(0x1A8, 0, 0, s8(email))
        p = self.wait(0x1A9)
        if not p:
            raise ProtocolError("нет 0x1a9")
        r = R(p.data)
        e = r.str8()
        known = r.u8()
        r.done()
        return known

    def login(self, email="a@b.c", password="secret", key="Player01", ver1="1.0.0.7", ver2="2.2.3"):
        data = s8(ver1) + s8(ver2) + s8(email) + s8(password) + s8(key)
        self.send(0x19A, 0, 0, data)
        p = self.wait(0x19B)
        if not p:
            raise ProtocolError("нет ответа на вход")
        if p.id1 == 0:
            return None, parse_failure(p)
        st = parse_lobby_state(p)
        self.id = p.id1
        self.nick = st["nick"]
        return st, 0

    def register(self, email, nick, password, key="", ver1="1.0.0.7", ver2="2.2.3", props="pur|0|dlc|0|ram|4"):
        data = s8(ver1) + s8(ver2) + s8(email) + s8(password) + s8(key) + s8(nick) + s8("") + s8(props)
        self.send(0x198, 0, 0, data)
        p = self.wait(0x199)
        if not p:
            raise ProtocolError("нет ответа на регистрацию")
        if p.id1 == 0:
            return None, parse_failure(p)
        st = parse_lobby_state(p)
        self.id = p.id1
        self.nick = st["nick"]
        return st, 0

    def create_room(self, desc='"room"\t""\t008C7', info="1|1|0|0|0|0", magic=0x30D42):
        data = struct.pack("<I", 8) + b"\x00" + s8(desc) + s8(info) + struct.pack("<IH", magic, 0)
        self.send(0x19C, self.id, 0, data)

    def join_room(self, host):
        self.send(0x19E, self.id, 0, struct.pack("<I", host))

    def leave_room(self):
        self.send(0x1A0, self.id, 0)

    def start_game(self, count=2):
        self.send(0x1A2, self.id, 0, struct.pack("<I", count))

    def update_room(self, desc, info):
        self.send(0x1AA, self.id, 0, s8(desc) + s8(info) + b"\x00" * 6)

    def lobby_message(self, text, to=0):
        self.send(0x196, self.id, to, s8(text))

    def room_message(self, text):
        self.send(0x194, self.id, 0, s8(text))

    def kick(self, target):
        self.send(0x1B5, self.id, 0, struct.pack("<I", target))
