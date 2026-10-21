# Сборка отдельного сервера c3server.exe из ядра лобби (core/LobbyServer.cpp).
#
#   python tools/c3server/build.py            # -> tools/c3server/dist/c3server.exe
#   python tools/c3server/build.py --out X    # в другую папку
#
# Нужна Visual Studio (cl.exe). Exe 32-битный, без внешних библиотек: копируется куда угодно и запускается.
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


def build(out_dir=None, extra_flags=""):
    out_dir = out_dir or os.path.join(HERE, "dist")
    os.makedirs(out_dir, exist_ok=True)
    work = os.path.join(tempfile.gettempdir(), "c3server_build")
    shutil.rmtree(work, ignore_errors=True)
    src = os.path.join(work, "src")
    os.makedirs(src)
    # C3SERVER_SOURCE — другой исходник ядра вместо core/LobbyServer.cpp: так проверяют сами проверки (мутации).
    shutil.copyfile(os.environ.get("C3SERVER_SOURCE") or os.path.join(CORE, "LobbyServer.cpp"),
                    os.path.join(src, "LobbyServer.cpp"))
    shutil.copyfile(os.path.join(CORE, "LobbyServer.h"), os.path.join(src, "LobbyServer.h"))
    shutil.copyfile(os.path.join(HERE, "shim", "pch.h"), os.path.join(src, "pch.h"))
    shutil.copyfile(os.path.join(HERE, "main.cpp"), os.path.join(src, "main.cpp"))
    exe = os.path.join(out_dir, "c3server.exe")
    bat = os.path.join(work, "build.bat")
    flags = "/nologo /EHsc /std:c++20 /utf-8 /O2 /MT /W3 /D_CRT_SECURE_NO_WARNINGS " + extra_flags
    lines = [
        "@echo off",
        'call "%s" >nul 2>nul' % VCVARS,
        'cd /d "%s"' % src,
        'cl %s /I"%s" "%s\\main.cpp" "%s\\LobbyServer.cpp" /Fe"%s" /Fo"%s\\\\" /link /SUBSYSTEM:CONSOLE'
        % (flags, EXT, src, src, exe, work),
        "exit /b %errorlevel%",
    ]
    with open(bat, "w", encoding="utf-8", newline="") as f:
        f.write("\r\n".join(lines) + "\r\n")
    r = subprocess.run(["cmd", "/c", bat], capture_output=True, text=True, encoding="cp866", errors="replace")
    out = (r.stdout or "") + (r.stderr or "")
    if r.returncode:
        print(out)
        return None
    for line in out.splitlines():
        if "warning" in line.lower():
            print(line)
    return exe


if __name__ == "__main__":
    out = None
    if "--out" in sys.argv:
        out = sys.argv[sys.argv.index("--out") + 1]
    exe = build(out)
    if not exe:
        print("сборка не удалась")
        sys.exit(1)
    print("готово:", exe)
