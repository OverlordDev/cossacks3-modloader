# Шлюз: всё, что обязано быть зелёным перед коммитом.
#
#   python tools/run_tests.py                     # проверки модлоадера
#   python tools/run_tests.py --mod examples/mods/iron_frontier
#                                                 # плюс стенды этого мода, если они есть
#   python tools/run_tests.py --strict            # ПРЕДУПРЕЖДЕНИЯ тоже провал (или C3_STRICT=1)
#   python tools/run_tests.py --verbose           # полный вывод каждого набора, не последняя строка
#   python tools/run_tests.py --timeout 1800      # секунд на набор (по умолчанию 900; C3_TEST_TIMEOUT)
#
# Предупреждение — строка "ПРЕДУПРЕЖДЕНИЕ: ..." в выводе набора, который остался зелёным, но чего-то
# не проверил (например, якоря патчей без файлов игры). Гейт собирает их в конце, под итогом:
# «зелёный» без предупреждений и «зелёный, но не всё проверено» — разные вещи. Строка
# "НЕ ПРОВЕРЕНО В ИГРЕ: ..." — известный открытый вопрос; показывается там же, --strict его не краснит.
#
# Игра не нужна: всё гоняется на подставном движке (tools/api_test/fake_game.lua)
# и на lua.exe из tools/api_test (на другой ОС — C3_LUA или lua 5.2+ из PATH).
#
# ЭТОТ ФАЙЛ — ЧАСТЬ ПРАВИЛ, А НЕ ЧАСТЬ ЗАДАЧИ. Кто выполняет задачу, тот не
# правит ни его, ни проверяльщики, которые он зовёт: иначе «зелёный шлюз»
# перестаёт что-либо значить. Именно так вышло с модом iron_frontier — стенд к
# нему писал тот же, кто писал код, заглушки подогнали под код, и всё было
# зелёным при полностью нерабочем моде.
# (Задача 9, усиление шлюза: правка сделана по прямому заданию владельца. Новые
# проверки идут парами «ловит заложенные ошибки» + сама проверка — как у modcheck.)
import argparse
import os
import shutil
import subprocess
import sys

# Вывод не должен зависеть от кодовой страницы консоли: в русской Windows это
# cp1251, и строка с тире или "ё" роняла бы скрипт на print.
if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
T = os.path.join(ROOT, "tools", "api_test")


def find_lua():
    env = os.environ.get("C3_LUA")
    if env and os.path.isfile(env):
        return env
    exe = os.path.join(T, "lua.exe")
    if os.path.isfile(exe):
        return exe
    for name in ("lua5.4", "lua5.3", "lua5.2", "lua"):
        found = shutil.which(name)
        if found:
            return found
    return exe


LUA = find_lua()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--mod", action="append", default=[],
                    help="папка мода: добавить его стенды, если они есть")
    ap.add_argument("--strict", action="store_true",
                    help="предупреждения тоже провал (то же: C3_STRICT=1)")
    ap.add_argument("--verbose", action="store_true", help="полный вывод каждого набора")
    ap.add_argument("--timeout", type=int, default=int(os.environ.get("C3_TEST_TIMEOUT", "900")),
                    help="секунд на набор (по умолчанию 900)")
    args = ap.parse_args()
    strict = args.strict or os.environ.get("C3_STRICT") == "1"

    if not os.path.isfile(LUA):
        sys.exit("нет Lua: положи lua.exe в tools/api_test, задай C3_LUA или поставь lua 5.2+ в PATH (искал %s)" % LUA)
    os.environ["C3_LUA"] = LUA  # check_lua_syntax.py берёт тот же интерпретатор

    # (заголовок, команда, рабочая папка)
    suites = [
        ("Pascal: функции существуют в диалекте игры",
         [sys.executable, os.path.join(ROOT, "tools", "check_pascal.py")], ROOT),
        # Сначала проверяем сам разбор Lua, потом уже то, что на нём построено:
        # если парсер врёт, проверка возвратов зелёная и бессмысленная.
        ("разбор Lua: арность на выверенных примерах",
         [sys.executable, os.path.join(ROOT, "tools", "luareturns.py")], ROOT),
        ("возвраты: берут столько значений, сколько отдают",
         [sys.executable, os.path.join(ROOT, "tools", "check_returns.py")], ROOT),
        # Синтаксис Lua — самым первым делом: битый файл роняет всё остальное
        # непонятными ошибками. Сначала проверяльщик на заведомо битых файлах:
        # проверка, которая оглохла, печатает "разобрались" так же уверенно.
        ("синтаксис Lua: проверяльщик ловит битые файлы",
         [sys.executable, os.path.join(ROOT, "tools", "check_lua_syntax.py"), "--selftest"], ROOT),
        ("синтаксис Lua: api, builtin, стенды",
         [sys.executable, os.path.join(ROOT, "tools", "check_lua_syntax.py")], ROOT),
        ("модули api: проверяльщик ловит заложенные ошибки",
         [sys.executable, os.path.join(ROOT, "tools", "check_api_modules.py"), "--selftest"], ROOT),
        ("модули api: номера, стенд, покрытие, имена",
         [sys.executable, os.path.join(ROOT, "tools", "check_api_modules.py")], ROOT),
        ("патчи: проверяльщик ловит заложенные ошибки",
         [sys.executable, os.path.join(ROOT, "tools", "check_patches.py"), "--selftest"], ROOT),
        ("патчи: команды, блоки, якоря (если есть игра)",
         [sys.executable, os.path.join(ROOT, "tools", "check_patches.py")], ROOT),
        # Каталог событий проверяется до стендов: если он разошёлся с core/,
        # модлоадер будет ругаться на настоящие имена событий в чужих модах.
        ("события: каталог совпадает с core/*.cpp",
         [sys.executable, os.path.join(ROOT, "tools", "check_events.py")], ROOT),
        ("api/59_events.lua: опечатки в именах событий",
         [LUA, "events_test.lua", ROOT], T),
        # Сначала modcheck на заведомо сломанном моде, потом уже на настоящих:
        # проверка, которая разучилась находить, тоже печатает "чисто".
        ("modcheck находит заложенные ошибки",
         [sys.executable, os.path.join(ROOT, "tools", "modcheck_test.py")], ROOT),
        ("modcheck: builtin-моды чистые",
         [sys.executable, os.path.join(ROOT, "tools", "modcheck.py"), "builtin/*"], ROOT),
        ("заготовка мода проходит modcheck",
         [sys.executable, os.path.join(ROOT, "tools", "newmod_test.py")], ROOT),
        ("стенд страницы инспектора: заглушки на месте",
         [sys.executable, os.path.join(ROOT, "tools", "api_test", "page_stand", "run.py"), "--check"], ROOT),
        ("мост страница->Lua компилируется",
         [sys.executable, os.path.join(ROOT, "tools", "bridge_test.py")], ROOT),
        ("api/*.lua на подставном движке", [LUA, "run.lua"], T),
        ("api/20_objects.lua: раскладка TObj",
         [LUA, "objects_test.lua", ROOT, "4", "1", "4", "0"], T),
        ("обвязка стенда api_stress_test",
         [LUA, "smoke_ast.lua", os.path.join(ROOT, "api"),
          os.path.join(ROOT, "examples", "mods", "api_stress_test")], T),
    ]

    # Стенды мода подключаются, только если лежат рядом: они не часть модлоадера.
    for mod in args.mod:
        mod = os.path.abspath(os.path.join(ROOT, mod))
        name = os.path.basename(mod.rstrip("\\/"))
        for stand, extra in (("if_smoke.lua", mod),
                             ("artillery_test.lua", os.path.join(mod, "lib")),
                             ("morale_test.lua", os.path.join(mod, "lib"))):
            if os.path.isfile(os.path.join(T, stand)) and os.path.isdir(mod):
                suites.append(("%s: %s" % (name, stand), [LUA, stand, extra], T))

    bad = []
    warnings = []  # (набор, строка) — зелёные наборы, что-то не проверившие
    for title, cmd, cwd in suites:
        # Набор, который не запустился или завис, — провал, а не traceback и не вечное ожидание.
        try:
            r = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True,
                               encoding="utf-8", errors="replace", timeout=args.timeout)
        except subprocess.TimeoutExpired:
            print("%-46s %s" % (title, "ЗАВИС: больше %d с" % args.timeout))
            bad.append((title, "", "таймаут"))
            continue
        except OSError as e:
            print("%-46s %s" % (title, "НЕ ЗАПУСТИЛСЯ: %s" % e))
            bad.append((title, "", str(e)))
            continue
        lines = [l for l in (r.stdout or "").strip().splitlines() if l.strip()]
        last = lines[-1] if lines else ((r.stderr or "").strip().splitlines() or [""])[-1]
        print("%-46s %s" % (title, last))
        if args.verbose:
            print((r.stdout or "").rstrip())
            print((r.stderr or "").rstrip())
        if r.returncode == 0:
            warnings += [(title, l.strip()) for l in lines if l.startswith(("ПРЕДУПРЕЖДЕНИЕ", "НЕ ПРОВЕРЕНО В ИГРЕ"))]
        if r.returncode != 0:
            bad.append((title, r.stdout, r.stderr))
        elif any(l.startswith(("FAIL", "ПРОВАЛ", "ПРОБЛЕМА")) for l in lines):
            # код 0, а в выводе провал: стенд забыл os.exit(1) — зелёный шлюз был бы ложью
            print("%-46s %s" % ("", "^ код возврата 0, но в выводе провал"))
            bad.append((title, r.stdout, "код возврата 0 при провале в выводе"))

    hard = [w for w in warnings if w[1].startswith("ПРЕДУПРЕЖДЕНИЕ")]
    if not bad:
        if warnings:
            print("\n===== предупреждения: гейт зелёный, но не всё проверено =====")
            for title, line in warnings:
                print("[%s]\n    %s" % (title, line))
        if strict and hard:
            print("\nстрогий режим: предупреждений %d — считаю провалом" % len(hard))
            return 1
        print("\nвсе проверки пройдены" +
              (", но с предупреждениями: %d (выше; --strict сделает их провалом)" % len(hard) if hard else ""))
        return 0
    for title, out, err in bad:
        print("\n===== %s =====" % title)
        print(out or "")
        print(err or "")
    print("провалов: %d" % len(bad))
    return 1


if __name__ == "__main__":
    sys.exit(main())
