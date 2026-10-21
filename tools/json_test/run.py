# Проверки JsonLua вне игры (глубина и размер недоверенного JSON).
#   python tools/json_test/run.py
# Нужен Visual Studio (cl.exe, x86). Всё временное - в TEMP.
import os, shutil, subprocess, sys, tempfile

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
CORE = os.path.join(ROOT, "Modloader For Cossacks 3", "core")
EXT = os.path.join(ROOT, "external")
STUBS = os.path.join(ROOT, "tools", "hub_test", "stubs")
VCVARS = r"C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars32.bat"
LUA_FILES = ("lapi lauxlib lbaselib lcode lcorolib lctype ldebug ldo ldump lfunc lgc  llex lmathlib lmem lobject "
             "lopcodes loslib lparser lstate lstring lstrlib ltable ltablib ltm lundump lutf8lib lvm lzio").split()


def main():
    build = os.path.join(tempfile.gettempdir(), "json_test_build")
    src, obj = os.path.join(build, "src"), os.path.join(build, "obj")
    os.makedirs(src, exist_ok=True)
    os.makedirs(obj, exist_ok=True)
    for n in ("JsonLua.cpp", "JsonLua.h", "SafeRun.h"):
        shutil.copyfile(os.path.join(CORE, n), os.path.join(src, n))
    shutil.copyfile(os.path.join(STUBS, "pch.h"), os.path.join(src, "pch.h"))
    shutil.copyfile(os.path.join(HERE, "main.cpp"), os.path.join(src, "main.cpp"))
    common = "/nologo /c /EHsc /O1 /MD /W0 /D_CRT_SECURE_NO_WARNINGS"  # /EHsc: Lua как C++ бросает исключения
    lines = ["@echo off", 'call "%s" >nul 2>nul' % VCVARS, 'cd /d "%s"' % build]
    for n in LUA_FILES:
        lines.append(r'if not exist "%s\%s.obj" cl %s /TP "%s\lua\%s.c" /Fo"%s\%s.obj"' % (obj, n, common, EXT, n, obj, n))
        lines.append("if errorlevel 1 exit /b 1")
    exe = os.path.join(build, "json_test.exe")
    lines.append(r'cl /nologo /EHsc /std:c++20 /utf-8 /O1 /MD /W3 /D_CRT_SECURE_NO_WARNINGS /I"%s" /I"%s\lua" /I"%s" '
                 r'"%s\main.cpp" "%s\JsonLua.cpp" "%s\*.obj" /Fe"%s" /Fo"%s\\\\" /link /SUBSYSTEM:CONSOLE'
                 % (EXT, EXT, src, src, src, obj, exe, build))
    lines.append("exit /b %errorlevel%")
    bat = os.path.join(build, "build.bat")
    with open(bat, "w", encoding="utf-8", newline="") as f:
        f.write("\r\n".join(lines) + "\r\n")
    r = subprocess.run(["cmd", "/c", bat], capture_output=True, text=True, encoding="cp866", errors="replace")
    if r.returncode:
        print((r.stdout or "") + (r.stderr or ""))
        print("сборка не удалась")
        return r.returncode
    t = subprocess.run([exe], capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=300)
    print((t.stdout or "").strip())
    if t.returncode:
        print("тест упал, код %d" % (t.returncode & 0xFFFFFFFF))
    return t.returncode


if __name__ == "__main__":
    sys.exit(main())
