# Проверка сервера лобби НАСТОЯЩИМ клиентом игры (не имитацией): запускает игру с модлоадером, игра сама поднимает
# сервер внутри DLL и подключается к нему как обычный клиент; рядом подключаются имитации (sim_client) и делают то,
# что делают игроки. Игра записывает в modloader.log, что она видит ([lobby] self-test ...), скрипт сверяет.
#
#   python tools/lobby_test/e2e_game.py            # ВНИМАНИЕ: запускает игру на этом компьютере (окно на ~1.5 минуты)
#   python tools/lobby_test/e2e_game.py --menu      # короткий запуск: меню модлоадера на вкладке Lobby и кадр с ним
#   python tools/lobby_test/e2e_game.py --accounts  # режим «аккаунты»: игра регистрируется, входит заново, входит с неверным паролем
#
# Нужно: собранный Release\Modloader For Cossacks 3.dll, modloader\dev.txt, закрытая игра. Игра убивается в конце.
import os
import re
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

from sim_client import Client, R, parse_room_created  # noqa: E402

GAME = r"C:\Program Files (x86)\Steam\steamapps\common\Cossacks 3"
LOG = os.path.join(GAME, "modloader", "modloader.log")
MARKER = os.path.join(GAME, "modloader", "lobby_selftest.txt")
TAB_SHOT = os.path.join(GAME, "modloader", "lobby_tab.bmp")
ACCOUNTS = os.path.join(GAME, "modloader", "data", "lobby", "accounts.json")
LAUNCHER = os.path.join(ROOT, "Release", "Cossacks3Launcher.exe")
PORT = 31523

passed = failed = 0


def check(title, cond, extra=None):
    global passed, failed
    if cond:
        passed += 1
    else:
        failed += 1
        print("FAIL " + title + ("  (%s)" % (extra,) if extra is not None else ""))


def log_text():
    try:
        return open(LOG, encoding="utf-8", errors="replace").read()
    except OSError:
        return ""


def last_selftest(pattern=r"self-test #(\d+): clients=(\d+) \[([^\]]*)\] sessions=(\d+) me=(\S+)"):
    found = re.findall(pattern, log_text())
    return found[-1] if found else None


def wait_for(pred, timeout, step=0.5):
    end = time.time() + timeout
    while time.time() < end:
        v = pred()
        if v:
            return v
        time.sleep(step)
    return None


def wait_state(clients=None, sessions=None, timeout=12.0, min_sessions=None):
    """Ждать, пока ИГРА (по её собственному запросу к клиенту) увидит нужное число игроков/комнат.
    Своя комната игры (LanCreateGame на 3-м шаге self-test) тоже считается, поэтому после неё точное число комнат
    зависит от времени — там нужен min_sessions."""
    start_round = last_selftest()
    base = int(start_round[0]) if start_round else 0

    def ok():
        s = last_selftest()
        if not s or int(s[0]) <= base:
            return None
        if clients is not None and int(s[1]) != clients:
            return None
        if sessions is not None and int(s[3]) != sessions:
            return None
        if min_sessions is not None and int(s[3]) < min_sessions:
            return None
        return s

    return wait_for(ok, timeout)


def bmp_to_png(src, dst):
    """BMP 32 bpp снизу вверх (так пишет Overlay) -> PNG; без PIL не делаем ничего."""
    try:
        from PIL import Image
    except ImportError:
        return False
    import struct
    raw = open(src, "rb").read()
    offset, w, h = struct.unpack_from("<I", raw, 10)[0], struct.unpack_from("<i", raw, 18)[0], struct.unpack_from("<i", raw, 22)[0]
    img = Image.frombuffer("RGBA", (w, abs(h)), raw[offset:], "raw", "BGRA", 0, -1 if h > 0 else 1)
    img.convert("RGB").save(dst)
    return True


def main_menu():
    """Меню модлоадера на вкладке Lobby: игра сама открывает его и снимает кадр вместе с меню."""
    subprocess.run(["taskkill", "/F", "/IM", "cossacks.exe"], capture_output=True)
    subprocess.run(["taskkill", "/F", "/IM", "Cossacks3Launcher.exe"], capture_output=True)
    time.sleep(1)
    for path in (LOG, TAB_SHOT):
        try:
            os.remove(path)
        except OSError:
            pass
    with open(MARKER, "w") as f:
        f.write("rounds=8\nmenu=1\n")
    env = dict(os.environ, SteamAppId="333420", SteamGameId="333420", SteamOverlayGameId="333420")
    game = subprocess.Popen([LAUNCHER, os.path.join(GAME, "cossacks.exe")], cwd=os.path.dirname(LAUNCHER), env=env,
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        shot = wait_for(lambda: os.path.exists(TAB_SHOT) and os.path.getsize(TAB_SHOT) > 1000, 120)
        check("игра сняла кадр с открытым меню (вкладка Lobby)", bool(shot))
        time.sleep(3)  # дать закрыть меню и дожить до конца self-test: игра не должна упасть
        alive = subprocess.run(["tasklist", "/FI", "IMAGENAME eq cossacks.exe"], capture_output=True).stdout or b""
        check("игра жива после отрисовки вкладки", b"cossacks.exe" in alive)
        if shot:
            out = os.path.join(os.environ.get("TEMP", "."), "lobby_tab.png")
            if bmp_to_png(TAB_SHOT, out):
                print("кадр с меню:", out)
    finally:
        subprocess.run(["taskkill", "/F", "/IM", "cossacks.exe"], capture_output=True)
        subprocess.run(["taskkill", "/F", "/IM", "Cossacks3Launcher.exe"], capture_output=True)
        try:
            os.remove(MARKER)
        except OSError:
            pass
    print("e2e_game --menu: %d passed, %d failed" % (passed, failed))
    return 1 if failed else 0


def main_accounts():
    """Режим аккаунтов настоящим клиентом: форма регистрации (LanPublicServerRegister), вход, вход с неверным паролем."""
    subprocess.run(["taskkill", "/F", "/IM", "cossacks.exe"], capture_output=True)
    subprocess.run(["taskkill", "/F", "/IM", "Cossacks3Launcher.exe"], capture_output=True)
    time.sleep(1)
    had_accounts = os.path.exists(ACCOUNTS)
    saved = open(ACCOUNTS, "rb").read() if had_accounts else None
    if had_accounts:
        os.remove(ACCOUNTS)  # начинаем с пустого хранилища; вернём в конце
    try:
        os.remove(LOG)
    except OSError:
        pass
    with open(MARKER, "w") as f:
        f.write("rounds=14\nauth=accounts\n")
    env = dict(os.environ, SteamAppId="333420", SteamGameId="333420", SteamOverlayGameId="333420")
    game = subprocess.Popen([LAUNCHER, os.path.join(GAME, "cossacks.exe")], cwd=os.path.dirname(LAUNCHER), env=env,
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        # self-test: 14 раундов по 2 с после выхода в меню
        done = wait_for(lambda: len(re.findall(r"self-test #\d+: clients=", log_text())) >= 13, 150)
        text = log_text()
        check("игра дошла до конца самопроверки", bool(done))
        check("регистрация: сервер записал новый аккаунт", "registered RegNick1 <selftest@example.com>" in text)
        check("регистрация: клиент вошёл под новым ником", re.search(r"clients=\d+ \[RegNick1,\] sessions=\d+ me=RegNick1#\d+", text) is not None)
        logins = len(re.findall(r"\[lobby\] login RegNick1 #", text))
        check("повторный вход под тем же паролем (всего входов под RegNick1 >= 2)", logins >= 2, logins)
        check("вход с неверным паролем отклонён", "login rejected" in text and "bad email or password" in text)
        check("аккаунт сохранён на диск", os.path.exists(ACCOUNTS))
        if os.path.exists(ACCOUNTS):
            body = open(ACCOUNTS, encoding="utf-8").read()
            check("в файле аккаунтов нет пароля открытым текстом", "selftest1" not in body and "RegNick1" in body)
    finally:
        subprocess.run(["taskkill", "/F", "/IM", "cossacks.exe"], capture_output=True)
        subprocess.run(["taskkill", "/F", "/IM", "Cossacks3Launcher.exe"], capture_output=True)
        for path in (MARKER,):
            try:
                os.remove(path)
            except OSError:
                pass
        time.sleep(1)
        try:
            os.remove(ACCOUNTS)
        except OSError:
            pass
        if saved is not None:
            with open(ACCOUNTS, "wb") as f:
                f.write(saved)
    print("лог игры (хвост):")
    for line in log_text().splitlines()[-16:]:
        print("   ", line[:200])
    print("e2e_game --accounts: %d passed, %d failed" % (passed, failed))
    return 1 if failed else 0


def main():
    if "--menu" in sys.argv:
        return main_menu()
    if "--accounts" in sys.argv:
        return main_accounts()
    subprocess.run(["taskkill", "/F", "/IM", "cossacks.exe"], capture_output=True)
    subprocess.run(["taskkill", "/F", "/IM", "Cossacks3Launcher.exe"], capture_output=True)
    time.sleep(1)
    try:
        os.remove(LOG)  # иначе в журнале остались строки прошлого запуска
    except OSError:
        pass
    with open(MARKER, "w") as f:
        f.write("rounds=45\ncreateroom=1\nchat=1\n")
    env = dict(os.environ, SteamAppId="333420", SteamGameId="333420", SteamOverlayGameId="333420")
    game = subprocess.Popen([LAUNCHER, os.path.join(GAME, "cossacks.exe")], cwd=os.path.dirname(LAUNCHER), env=env,
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        first = wait_for(lambda: last_selftest(), 120)
        check("игра запустилась, подняла сервер и вошла в него как клиент", first is not None)
        if not first:
            print(log_text()[-1500:])
            return
        check("клиент видит себя: SelfTest", "SelfTest" in first[2] and first[4].startswith("SelfTest#"), first)

        # --- вторым и третьим входят имитации ---
        bob = Client(PORT)
        st, e = bob.login(email="bob@example.com", password="x", key="Bob")
        check("имитация Bob вошла в сервер внутри игры", st is not None and any(p["nick"] == "SelfTest" for p in st["players"]), e)
        s = wait_state(clients=2)
        check("настоящий клиент увидел Bob в списке игроков", s is not None and "Bob" in s[2], s)
        carol = Client(PORT)
        st, _ = carol.login(email="carol@example.com", password="x", key="Carol")
        s = wait_state(clients=3)
        check("настоящий клиент увидел Carol", s is not None and "Carol" in s[2], s)

        # --- комната от имитации ---
        bob.create_room(desc='"Bob room"\t""\t008C7', info="1|1|0|0|0|0")
        s = wait_state(sessions=1)
        check("настоящий клиент увидел комнату Bob (0x19d разобран)", s is not None, s)
        carol.join_room(bob.id)
        bob.update_room('"Bob room"\t""\t008C7', "1|2|0|0|0|0")
        time.sleep(2.5)
        check("после входа Carol и обновления комнаты клиент жив и видит комнату", wait_state(min_sessions=1) is not None)

        # --- чат: клиент получает сообщение ---
        before = last_selftest(r"self-test #\d+: chatind=(\d+)")
        bob.lobby_message("hello from Bob")
        time.sleep(4.5)
        after = last_selftest(r"self-test #\d+: chatind=(\d+)")
        check("настоящий клиент принял сообщение чата (счётчик чата вырос)",
              after is not None and (before is None or int(after) > int(before)), (before, after))

        # --- от клиента-игры: комната и чат (self-test делает это на 3-м и 5-м шаге) ---
        made = wait_for(lambda: "LanCreateGame called" in log_text(), 40)
        check("игра вызвала LanCreateGame", bool(made))
        p = bob.wait(0x19D, timeout=10, pred=lambda q: parse_room_created(q)["desc"].find("E2E room") >= 0)
        check("имитация получила от настоящего клиента 0x19d с названием комнаты", p is not None)
        if p:
            rc = parse_room_created(p)
            check("раскладка 0x19c от настоящего клиента: 8, описание в кавычках, табуляции", rc["eight"] == 8 and rc["desc"].startswith('"E2E room"') and rc["desc"].count("\t") == 2, rc)
        m = bob.wait(0x197, timeout=15, pred=lambda q: b"hello from the game" in q.data)
        check("имитация получила чат-сообщение от настоящего клиента (0x196 -> 0x197)", m is not None)

        # --- выход ---
        carol.close()
        bob.close()
        s = wait_state(clients=1, timeout=12)
        check("после ухода имитаций клиент видит только себя", s is not None, s)
        print("лог игры (хвост):")
        for line in log_text().splitlines()[-12:]:
            print("   ", line[:200])
    finally:
        subprocess.run(["taskkill", "/F", "/IM", "cossacks.exe"], capture_output=True)
        subprocess.run(["taskkill", "/F", "/IM", "Cossacks3Launcher.exe"], capture_output=True)
        try:
            os.remove(MARKER)
        except OSError:
            pass
    print("e2e_game: %d passed, %d failed" % (passed, failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
