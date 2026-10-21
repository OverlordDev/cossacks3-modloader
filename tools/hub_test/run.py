# Сборка и запуск проверок ModHub вне игры: настоящие Http/Zip/Hub/StoreApi против подставного GitHub.
#
#   python tools/hub_test/run.py            # обычная сборка
#   python tools/hub_test/run.py --asan     # с AddressSanitizer: точнее ловит порчу памяти
#
# Нужны: Visual Studio (cl.exe, x86). Всё временное — в папке TEMP. Сеть наружу не нужна: mock слушает 127.0.0.1.
import os
import shutil
import subprocess
import sys
import tempfile

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
CORE = os.path.join(ROOT, "Modloader For Cossacks 3", "core")
EXT = os.path.join(ROOT, "external")
VCVARS = r"C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars32.bat"

LUA_FILES = ("lapi lauxlib lbaselib lcode lcorolib lctype ldebug ldo ldump lfunc lgc llex lmathlib lmem lobject "
             "lopcodes loslib lparser lstate lstring lstrlib ltable ltablib ltm lundump lutf8lib lvm lzio").split()
SOURCES = ("Hub", "Http", "Zip", "StoreApi", "JsonLua")


def write_bat(path, lines):
    with open(path, "w", encoding="utf-8", newline="") as f:
        f.write("\r\n".join(lines) + "\r\n")


def main():
    asan = "--asan" in sys.argv
    build = os.path.join(tempfile.gettempdir(), "hub_test_build" + ("_asan" if asan else ""))
    src = os.path.join(build, "src")
    obj = os.path.join(build, "obj")
    os.makedirs(src, exist_ok=True)
    os.makedirs(obj, exist_ok=True)
    for name in SOURCES:
        for ext in (".cpp", ".h"):
            shutil.copyfile(os.path.join(CORE, name + ext), os.path.join(src, name + ext))
    shutil.copyfile(os.path.join(CORE, "DetachingThread.h"), os.path.join(src, "DetachingThread.h"))
    for name in ("pch.h", "Console.h"):
        shutil.copyfile(os.path.join(HERE, "stubs", name), os.path.join(src, name))
    shutil.copyfile(os.path.join(HERE, "hub_test.cpp"), os.path.join(src, "hub_test.cpp"))

    exe = os.path.join(build, "hub_test.exe")
    common = "/nologo /c /EHsc /O1 /MD /W0 /D_CRT_SECURE_NO_WARNINGS"  # /EHsc обязателен: Lua как C++ бросает исключения
    lines = ["@echo off", 'call "%s" >nul 2>nul' % VCVARS, 'cd /d "%s"' % build]
    lines.append(r'if not exist "%s\miniz.obj" cl %s "%s\miniz\miniz.c" /Fo"%s\miniz.obj"' % (obj, common, EXT, obj))
    lines.append("if errorlevel 1 exit /b 1")
    for name in LUA_FILES:
        lines.append(r'if not exist "%s\%s.obj" cl %s /TP "%s\lua\%s.c" /Fo"%s\%s.obj"' % (obj, name, common, EXT, name, obj, name))
        lines.append("if errorlevel 1 exit /b 1")
    flags = "/nologo /EHsc /std:c++20 /utf-8 /O1 /MD /W3 /Zi /D_CRT_SECURE_NO_WARNINGS"
    if asan:
        flags += " /fsanitize=address"
    sources = ['"%s\\hub_test.cpp"' % src] + ['"%s\\%s.cpp"' % (src, n) for n in SOURCES]
    lines.append('cl %s /I"%s" /I"%s\\lua" /I"%s" %s "%s\\*.obj" /Fe"%s" /Fo"%s\\\\" /link /DEBUG /MAP /SUBSYSTEM:CONSOLE'
                 % (flags, EXT, EXT, src, " ".join(sources), obj, exe, build))
    lines.append("exit /b %errorlevel%")
    bat = os.path.join(build, "build.bat")
    write_bat(bat, lines)
    r = subprocess.run(["cmd", "/c", bat], capture_output=True, text=True, encoding="cp866", errors="replace")
    out = (r.stdout or "") + (r.stderr or "")
    if r.returncode:
        print(out)
        print("сборка не удалась")
        return r.returncode
    for w in [l for l in out.splitlines() if "warning" in l.lower() and ("Hub" in l or "Http" in l or "Zip" in l or "Store" in l)][:10]:
        print(w)

    # mock-сервер на свободном порту
    srv = subprocess.Popen([sys.executable, os.path.join(HERE, "mock_github.py"), "0"], stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True)
    try:
        line = srv.stdout.readline()
        port = int(line.strip().split()[-1])
        work = os.path.join(build, "game")
        if asan:
            # рантайм AddressSanitizer лежит рядом с компилятором — нужно окружение Visual Studio
            run_bat = os.path.join(build, "run.bat")
            write_bat(run_bat, ["@echo off", 'call "%s" >nul 2>nul' % VCVARS, '"%s" %d "%s"' % (exe, port, work)])
            cmd = ["cmd", "/c", run_bat]
        else:
            cmd = [exe, str(port), work]
        t = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=900)
        print((t.stdout or "").strip())
        if t.stderr and t.stderr.strip():
            print(t.stderr.strip())
        return t.returncode
    finally:
        srv.terminate()


if __name__ == "__main__":
    sys.exit(main())
