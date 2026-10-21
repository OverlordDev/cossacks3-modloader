# Проверки WndChain (оконные процедуры ScriptRunner/Overlay на одном окне) вне игры: настоящие окна, без игры.
#   python tools/wndchain_test/run.py            # сборка и запуск
#   python tools/wndchain_test/run.py --keep     # оставить каталог сборки (путь выводится)
# Нужен Visual Studio (cl.exe, x86). Всё временное — в TEMP.
import os, shutil, subprocess, sys, tempfile

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
CORE = os.path.join(ROOT, "Modloader For Cossacks 3", "core")
STUBS = os.path.join(ROOT, "tools", "hub_test", "stubs")
VCVARS = r"C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars32.bat"


def main():
    build = os.path.join(tempfile.gettempdir(), "wndchain_test_build")
    shutil.rmtree(build, ignore_errors=True)
    os.makedirs(build)
    for name in ("WndChain.cpp", "WndChain.h"):
        shutil.copyfile(os.path.join(CORE, name), os.path.join(build, name))
    shutil.copyfile(os.path.join(STUBS, "pch.h"), os.path.join(build, "pch.h"))
    shutil.copyfile(os.path.join(HERE, "wndchain_test.cpp"), os.path.join(build, "wndchain_test.cpp"))
    exe = os.path.join(build, "wndchain_test.exe")
    lines = ["@echo off", 'call "%s" >nul 2>nul' % VCVARS, 'cd /d "%s"' % build,
             r'cl /nologo /EHsc /std:c++20 /utf-8 /O1 /MT /W3 /D_CRT_SECURE_NO_WARNINGS /I"%s" '
             r'wndchain_test.cpp WndChain.cpp /Fe"%s" /link /SUBSYSTEM:CONSOLE user32.lib' % (build, exe),
             "exit /b %errorlevel%"]
    bat = os.path.join(build, "build.bat")
    with open(bat, "w", encoding="utf-8", newline="") as f:
        f.write("\r\n".join(lines) + "\r\n")
    r = subprocess.run(["cmd", "/c", bat], capture_output=True, text=True, encoding="cp866", errors="replace")
    if r.returncode:
        print((r.stdout or "") + (r.stderr or ""))
        print("сборка не удалась")
        return r.returncode or 1
    t = subprocess.run([exe], capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=120)
    print((t.stdout or "").strip())
    if t.returncode:
        print("тест упал, код 0x%08X" % (t.returncode & 0xFFFFFFFF))
    if "--keep" in sys.argv:
        print("каталог сборки:", build)
    else:
        shutil.rmtree(build, ignore_errors=True)
    return 1 if t.returncode else 0


if __name__ == "__main__":
    sys.exit(main())
