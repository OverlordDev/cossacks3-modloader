# Матч двух НАСТОЯЩИХ экземпляров игры через наш сервер: хозяин поднимает сервер в своей игре, создаёт комнату, второй
# экземпляр входит, жмёт «готов», хозяин стартует партию — оба доходят до загрузки/игры.
#
#   python tools/lobby_test/e2e_match.py           # ВНИМАНИЕ: запускает ДВЕ копии игры (по ~0.5–1 ГБ каждая)
#
# Как это устроено: игра пускает второй экземпляр только с параметром -restart (проверка мьютекса "UnicornStartup" в
# начале программы). Экземпляры различаются переменной окружения C3ML_INSTANCE (у каждого свои журналы
# modloader.<имя>.log и e2e_<имя>.log), сценарии лежат в tools/lobby_test/e2e/*.pas — их исполняет драйвер в
# core/LobbyApi.cpp (нужен modloader/dev.txt). Игры в конце убиваются.
import ctypes
import os
import re
import subprocess
import sys
import threading
import time
from ctypes import wintypes

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

GAME = r"C:\Program Files (x86)\Steam\steamapps\common\Cossacks 3"
MOD = os.path.join(GAME, "modloader")
LAUNCHER = os.path.join(ROOT, "Release", "Cossacks3Launcher.exe")
SCRIPTS = os.path.join(HERE, "e2e")

passed = failed = 0


def check(title, cond, extra=None):
    global passed, failed
    if cond:
        passed += 1
    else:
        failed += 1
        print("FAIL " + title + ("  (%s)" % (extra,) if extra is not None else ""))


def read(path):
    try:
        return open(path, encoding="utf-8", errors="replace").read()
    except OSError:
        return ""


class KeepVisible(threading.Thread):
    """Игра сворачивает окно при потере фокуса (полный экран), а свёрнутое окно не рисует кадры — хозяин в фоне
    замирает и не обновляет комнату. Раз в полсекунды разворачиваем свёрнутые окна игр, не отнимая фокус."""

    def __init__(self):
        super().__init__(daemon=True)
        self.stop_flag = threading.Event()
        self.restored = 0

    def run(self):
        user32 = ctypes.windll.user32
        enum_proc = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
        while not self.stop_flag.is_set():
            try:
                out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq cossacks.exe", "/FO", "CSV", "/NH"],
                                     capture_output=True).stdout.decode("cp866", "replace")
                pids = set()
                for line in out.splitlines():
                    parts = line.split(",")
                    if len(parts) > 1 and parts[0].strip().startswith('"'):
                        try:
                            pids.add(int(parts[1].strip('"')))
                        except ValueError:
                            pass

                def cb(hwnd, lparam):
                    pid = wintypes.DWORD()
                    user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
                    if pid.value in pids and user32.IsIconic(hwnd):
                        cls = ctypes.create_unicode_buffer(64)
                        user32.GetClassNameW(hwnd, cls, 64)
                        if cls.value == "TMainForm":
                            user32.ShowWindow(hwnd, 4)  # SW_SHOWNOACTIVATE: показать, не активируя
                            self.restored += 1
                    return True

                user32.EnumWindows(enum_proc(cb), 0)
            except Exception:
                pass
            self.stop_flag.wait(0.5)


def killall():
    for p in ("cossacks.exe", "Cossacks3Launcher.exe"):
        subprocess.run(["taskkill", "/F", "/IM", p], capture_output=True)


class Desktop:
    """Отдельный рабочий стол Windows для второго экземпляра. Игра приостанавливает главный цикл, когда её окно
    теряет активность (Application.OnDeactivate), а два окна на одном столе не могут быть активны одновременно:
    свёрнутый/фоновый экземпляр замирает и не обновляет комнату, не играет партию. На своём столе окно активно
    всегда, фокус первого экземпляра не трогается."""

    def __init__(self, name):
        self.name = name
        self.handle = ctypes.windll.user32.CreateDesktopW(name, None, None, 0, 0x000F01FF, None)  # DESKTOP_ALL_ACCESS-ish
        if not self.handle:
            raise OSError("CreateDesktop не удался: %d" % ctypes.GetLastError())

    def close(self):
        if self.handle:
            ctypes.windll.user32.CloseDesktop(self.handle)
            self.handle = None


def spawn_on_desktop(args, env, cwd, desktop):
    """CreateProcessW с lpDesktop. Возвращает идентификатор процесса."""

    class STARTUPINFOW(ctypes.Structure):
        _fields_ = [("cb", wintypes.DWORD), ("lpReserved", wintypes.LPWSTR), ("lpDesktop", wintypes.LPWSTR),
                    ("lpTitle", wintypes.LPWSTR), ("dwX", wintypes.DWORD), ("dwY", wintypes.DWORD),
                    ("dwXSize", wintypes.DWORD), ("dwYSize", wintypes.DWORD), ("dwXCountChars", wintypes.DWORD),
                    ("dwYCountChars", wintypes.DWORD), ("dwFillAttribute", wintypes.DWORD), ("dwFlags", wintypes.DWORD),
                    ("wShowWindow", wintypes.WORD), ("cbReserved2", wintypes.WORD), ("lpReserved2", ctypes.c_void_p),
                    ("hStdInput", wintypes.HANDLE), ("hStdOutput", wintypes.HANDLE), ("hStdError", wintypes.HANDLE)]

    class PROCESS_INFORMATION(ctypes.Structure):
        _fields_ = [("hProcess", wintypes.HANDLE), ("hThread", wintypes.HANDLE), ("dwProcessId", wintypes.DWORD),
                    ("dwThreadId", wintypes.DWORD)]

    si = STARTUPINFOW()
    si.cb = ctypes.sizeof(si)
    si.lpDesktop = "WinSta0\\" + desktop.name
    pi = PROCESS_INFORMATION()
    cmd = subprocess.list2cmdline(args)
    block = "".join("%s=%s\0" % (k, v) for k, v in env.items()) + "\0"
    ok = ctypes.windll.kernel32.CreateProcessW(None, ctypes.create_unicode_buffer(cmd), None, None, False,
                                              0x00000400,  # CREATE_UNICODE_ENVIRONMENT
                                              ctypes.create_unicode_buffer(block, len(block) + 1), cwd, ctypes.byref(si),
                                              ctypes.byref(pi))
    if not ok:
        raise OSError("CreateProcess не удался: %d" % ctypes.GetLastError())
    ctypes.windll.kernel32.CloseHandle(pi.hThread)
    ctypes.windll.kernel32.CloseHandle(pi.hProcess)
    return pi.dwProcessId


def start(instance, script, extra_args=(), desktop=None):
    env = dict(os.environ, SteamAppId="333420", SteamGameId="333420", SteamOverlayGameId="333420",
               C3ML_INSTANCE=instance, C3ML_E2E_SCRIPT=os.path.join(SCRIPTS, script), C3ML_LOBBY_TRACE="1")
    args = [LAUNCHER, os.path.join(GAME, "cossacks.exe"), *extra_args]
    if desktop is not None:
        return spawn_on_desktop(args, env, os.path.dirname(LAUNCHER), desktop)
    return subprocess.Popen(args, cwd=os.path.dirname(LAUNCHER), env=env, stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL)


MODSTATE = os.path.join(MOD, "modstate.txt")


def clean_modstate():
    """Матч проверяет сервер, а не чужие моды: на время запуска отключаем ВСЕ моды (и встроенные), файл потом вернём.
    Общие (shared) моды создают объекты на старте партии, и при разном порядке у хоста и клиента игра честно
    сообщает о рассинхроне — к серверу это отношения не имеет."""
    ids = []
    for folder in ("mods", "builtin"):
        path = os.path.join(MOD, folder)
        if os.path.isdir(path):
            ids += [n for n in os.listdir(path) if os.path.isdir(os.path.join(path, n))]
    old = None
    try:
        old = open(MODSTATE, "rb").read()
    except OSError:
        pass
    text = "# e2e_match: все моды отключены на время проверки\n" + "".join("%s=0\n" % i for i in sorted(set(ids)))
    open(MODSTATE, "w", encoding="utf-8", newline="").write(text)
    return old


def restore_modstate(old):
    if old is None:
        try:
            os.remove(MODSTATE)
        except OSError:
            pass
    else:
        with open(MODSTATE, "wb") as f:
            f.write(old)


def main():
    killall()
    time.sleep(1)
    saved_modstate = clean_modstate() if "--with-mods" not in sys.argv else None
    restore = "--with-mods" not in sys.argv
    keeper = KeepVisible()
    keeper.start()
    for name in os.listdir(MOD):
        if name.startswith("e2e_") or re.match(r"modloader\.(host|client)\.", name):
            try:
                os.remove(os.path.join(MOD, name))
            except OSError:
                pass
    try:
        start("host", "host.pas")
        # клиент стартует, когда хозяин уже в меню и поднял сервер
        t0 = time.time()
        while time.time() - t0 < 120 and "server listening" not in read(os.path.join(MOD, "e2e_host.log")):
            time.sleep(0.5)
        check("хозяин поднял сервер в своей игре", "server listening" in read(os.path.join(MOD, "e2e_host.log")))
        desktop = None
        if "--hidden-desktop" in sys.argv:  # попытка: игра на скрытом столе не доходит до меню (нет вывода OpenGL)
            desktop = Desktop("C3E2E_client")
        start("client", "client.pas", ("-restart",), desktop)

        end = time.time() + 600
        done = {"host": False, "client": False}
        while time.time() < end and not all(done.values()):
            time.sleep(1)
            for who in done:
                if "E2E RESULT" in read(os.path.join(MOD, "e2e_%s.log" % who)):
                    done[who] = True
        for who in ("host", "client"):
            text = read(os.path.join(MOD, "e2e_%s.log" % who))
            check("сценарий %s завершился" % who, done[who])
            check("сценарий %s без провалов" % who, "E2E RESULT: ok" in text, "FAIL" in text)
            print("--- журнал %s ---" % who)
            print(text.replace("\r\n", "\n")[-3500:])
        print("--- журнал сервера (хозяин), хвост ---")
        log = read(os.path.join(MOD, "modloader.host.log"))
        for line in log.splitlines():
            if "[lobby]" in line:
                print("  ", line[:200])
        # обе игры должны были войти в партию (gamestage = 2), а сервер — отметить старт
        check("сервер отметил старт партии", "game started in room" in log)
        texts = {w: read(os.path.join(MOD, "e2e_%s.log" % w)) for w in ("host", "client")}
        for who, text in texts.items():
            check("%s: партия дошла до gamestage=2 и LanReady" % who,
                  re.search(r"gamestage=2 .*\n.*lanready=True", text) is not None)
        dbg = {w: read(os.path.join(MOD, "modloader.%s.debug.log" % w)) for w in ("host", "client")}
        for who, text in dbg.items():
            check("%s: нет рассинхрона (leInvalidSynch)" % who, "leInvalidSynch" not in text)
        m_host = re.search(r"MapNextUniqId = (\d+)", dbg["host"])
        m_client = re.search(r"MapNextUniqId = (\d+)", dbg["client"])
        check("карта сгенерирована одинаково (число объектов совпало)", m_host and m_client and m_host.group(1) == m_client.group(1),
              (m_host and m_host.group(1), m_client and m_client.group(1)))

        # Приказ клиента: оба экземпляра снимают суммы координат объектов обоих игроков каждые 5 с. Отряд встаёт —
        # значения перестают меняться. Итог у хозяина должен отличаться от положения ДО приказа (приказ дошёл через
        # сервер до хозяина и исполнен там) и совпасть с итогом клиента с точностью до долей единицы на юнит:
        # движок не обещает побитового совпадения (хозяин принимает приказ позже, расходятся мелкие столкновения).
        def parse(text):
            out = []
            for m in re.finditer(r"pascal\(line \d+\) -> T=([\d.]+) p0:n=(\d+),sx=(-?[\d.]+),sz=(-?[\d.]+) p1:n=(\d+),sx=(-?[\d.]+),sz=(-?[\d.]+)", text):
                out.append((float(m.group(1)), int(m.group(2)), float(m.group(3)), float(m.group(4)),
                            int(m.group(5)), float(m.group(6)), float(m.group(7))))
            return out

        def before_order(text):
            m = re.search(r"PROBE-BEFORE\r?\n[^\n]*pascal\(line \d+\) -> T=[\d.]+ p0:n=\d+,sx=-?[\d.]+,sz=-?[\d.]+ "
                          r"p1:n=\d+,sx=(-?[\d.]+),sz=(-?[\d.]+)", text)
            return (float(m.group(1)), float(m.group(2))) if m else None

        host_s, client_s = parse(texts["host"]), parse(texts["client"])
        before = before_order(texts["client"])
        check("хозяин снял ряд замеров мира", len(host_s) >= 6, len(host_s))
        check("клиент снял ряд замеров мира", len(client_s) >= 6, len(client_s))
        check("замер до приказа получен", before is not None)
        if host_s and client_s and before:
            h, c = host_s[-1], client_s[-1]
            h_move = abs(h[5] - before[0]) + abs(h[6] - before[1])
            c_move = abs(c[5] - before[0]) + abs(c[6] - before[1])
            check("приказ исполнен у клиента (отряд сдвинулся)", c_move > 40, c_move)
            check("приказ дошёл до хозяина и исполнен там (отряд сдвинулся)", h_move > 40, h_move)
            diff = abs(h[5] - c[5]) + abs(h[6] - c[6])
            check("итоговое положение отряда у хозяина и клиента совпало (в пределах 0.3 на юнита)", diff < 0.3 * 18 * 2, diff)
            check("число объектов игроков одинаково у обоих", (h[1], h[4]) == (c[1], c[4]), ((h[1], h[4]), (c[1], c[4])))
            check("отряд хозяина (игрок 0) не двигался и совпал у обоих", abs(h[2] - c[2]) + abs(h[3] - c[3]) < 0.01)
            print("   до приказа (клиент):  p1 sx=%.2f sz=%.2f" % before)
            print("   итог у хозяина:       p1 sx=%.2f sz=%.2f (T=%.0f)" % (h[5], h[6], h[0]))
            print("   итог у клиента:       p1 sx=%.2f sz=%.2f (T=%.0f)" % (c[5], c[6], c[0]))
            print("   расхождение итогов:    %.2f суммарно по 18 юнитам (%.3f на юнит)" % (diff, diff / 36))
    finally:
        keeper.stop_flag.set()
        print("   окон развёрнуто наблюдателем: %d" % keeper.restored)
        killall()
        if restore:
            time.sleep(1)
            restore_modstate(saved_modstate)
    print("e2e_match: %d passed, %d failed" % (passed, failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
