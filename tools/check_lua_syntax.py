# Синтаксис всех Lua-файлов модлоадера — без запуска игры и без исполнения кода.
#
#   python tools/check_lua_syntax.py             # проверить
#   python tools/check_lua_syntax.py --selftest  # убедиться, что проверка вообще ловит
#
# ЗАЧЕМ. Стенды api грузят не всё: модуль, который стенд не трогает, мог бы
# лежать со сломанной скобкой — и гейт был бы зелёным, а в игре модуль не
# поднялся бы. Здесь каждый файл просто прогоняется через loadfile.
#
# Что проверяется: api/*.lua, builtin/**/*.lua, tools/api_test/*.lua (сами стенды —
# битый стенд даёт ложную зелень или ложный провал), tools/modcheck_helper.lua.
# НЕ проверяется tools/api_test/broken_mod: он сломан нарочно, для modcheck_test.
import os
import subprocess
import sys
import tempfile

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
T = os.path.join(ROOT, "tools", "api_test")
def find_lua():
    """C3_LUA (его ставит run_tests.py) → tools/api_test/lua.exe → lua из PATH (5.2+)."""
    import shutil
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
RUNNER = os.path.join(T, "syntax_all.lua")


def collect():
    files = []

    def add_dir(path, recursive):
        if not os.path.isdir(path):
            return
        for dirpath, dirs, names in os.walk(path):
            for n in sorted(names):
                if n.endswith(".lua"):
                    files.append(os.path.join(dirpath, n))
            if not recursive:
                break
            dirs.sort()

    add_dir(os.path.join(ROOT, "api"), False)
    add_dir(os.path.join(ROOT, "builtin"), True)
    add_dir(T, False)
    helper = os.path.join(ROOT, "tools", "modcheck_helper.lua")
    if os.path.isfile(helper):
        files.append(helper)
    return files


def run_runner(paths):
    with tempfile.NamedTemporaryFile("w", suffix=".txt", delete=False, encoding="utf-8") as tmp:
        tmp.write("\n".join(paths) + "\n")
        listing = tmp.name
    try:
        r = subprocess.run([LUA, RUNNER, listing], cwd=T, capture_output=True, text=True,
                           encoding="utf-8", errors="replace", timeout=300)
    finally:
        os.unlink(listing)
    return r.returncode, (r.stdout or "") + (r.stderr or "")


def selftest():
    # Заведомо битые файлы обязаны дать провал, заведомо целый — зелень.
    with tempfile.TemporaryDirectory() as d:
        cases = {
            "good.lua": ("local t = { a = 1 }\nfunction t.f(x) return x + 1 end\nreturn t\n", 0),
            "bad_eq.lua": ("local x = = 1\n", 1),
            "bad_unclosed.lua": ("function f(x)\n  if x then\n    return 1\n", 1),
            "bad_string.lua": ("local s = 'abc\nreturn s\n", 1),
        }
        failed = 0
        for name, (src, want) in cases.items():
            p = os.path.join(d, name)
            with open(p, "w", encoding="utf-8") as fh:
                fh.write(src)
            rc, out = run_runner([p])
            ok = (rc == 0) == (want == 0) and (want == 0 or name in out)
            print("%s %s" % ("ok  " if ok else "ПРОВАЛ", name))
            if not ok:
                failed += 1
                print(out)
        # пустой список не должен считаться «всё хорошо»
        rc, out = run_runner([])
        if rc == 0:
            print("ПРОВАЛ: пустой список дал зелень")
            failed += 1
    if failed:
        print("проверяльщик синтаксиса разучился ловить: %d" % failed)
        return 1
    print("проверяльщик синтаксиса ловит битые файлы")
    return 0


def main():
    if not os.path.isfile(LUA):
        sys.exit("нет Lua: положи lua.exe в tools/api_test, задай C3_LUA или поставь lua 5.2+ в PATH (искал " + LUA + ")")
    if "--selftest" in sys.argv:
        return selftest()
    files = collect()
    if not any(f.startswith(os.path.join(ROOT, "api")) for f in files):
        print("не нашёл api/*.lua — проверять нечего")
        return 1
    rc, out = run_runner(files)
    print(out.strip())
    return rc


if __name__ == "__main__":
    sys.exit(main())
