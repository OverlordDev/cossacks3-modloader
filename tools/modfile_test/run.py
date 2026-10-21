# Проверки ModFile (Lua mod.read) вне игры.   python tools/modfile_test/run.py
import os, shutil, subprocess, sys, tempfile

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
CORE = os.path.join(ROOT, "Modloader For Cossacks 3", "core")
STUBS = os.path.join(ROOT, "tools", "hub_test", "stubs")
VCVARS = r"C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars32.bat"


def main():
    build = os.path.join(tempfile.gettempdir(), "modfile_test_build")
    src = os.path.join(build, "src")
    os.makedirs(src, exist_ok=True)
    for n in ("ModFile.cpp", "ModFile.h"):
        shutil.copyfile(os.path.join(CORE, n), os.path.join(src, n))
    shutil.copyfile(os.path.join(STUBS, "pch.h"), os.path.join(src, "pch.h"))
    shutil.copyfile(os.path.join(HERE, "main.cpp"), os.path.join(src, "main.cpp"))
    exe = os.path.join(build, "modfile_test.exe")
    bat = os.path.join(build, "build.bat")
    with open(bat, "w", encoding="utf-8", newline="") as f:
        f.write("\r\n".join(["@echo off", 'call "%s" >nul 2>nul' % VCVARS, 'cd /d "%s"' % build,
                             r'cl /nologo /EHsc /std:c++20 /utf-8 /O1 /MD /W3 /D_CRT_SECURE_NO_WARNINGS /I"%s" '
                             r'"%s\main.cpp" "%s\ModFile.cpp" /Fe"%s" /Fo"%s\\" /link /SUBSYSTEM:CONSOLE'
                             % (src, src, src, exe, build), "exit /b %errorlevel%"]) + "\r\n")
    r = subprocess.run(["cmd", "/c", bat], capture_output=True, text=True, encoding="cp866", errors="replace")
    if r.returncode:
        print((r.stdout or "") + (r.stderr or ""))
        print("сборка не удалась")
        return r.returncode
    t = subprocess.run([exe, build], capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=300)
    print((t.stdout or "").strip())
    return t.returncode


if __name__ == "__main__":
    sys.exit(main())
