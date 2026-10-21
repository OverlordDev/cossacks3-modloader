# Сборка и запуск проверок аудио-ядра вне игры.
#
#   python tools/audio_test/run.py            # математика + декодеры
#   python tools/audio_test/run.py --engine   # плюс движок на настоящем openal32.dll игры (играет тихо, доли секунды)
#
# Нужны: Visual Studio (cl.exe, x86), pip install soundfile numpy. Всё временное — в системной папке TEMP.
import argparse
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
EXT = os.path.join(ROOT, "external", "audio")
VCVARS = r"C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars32.bat"
GAME = r"C:\Program Files (x86)\Steam\steamapps\common\Cossacks 3"


def run(cmd):
    r = subprocess.run(cmd, capture_output=True, text=True, encoding="cp866", errors="replace")
    return r.returncode, (r.stdout or "") + (r.stderr or "")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--engine", action="store_true", help="гонять движок на настоящем OpenAL")
    ap.add_argument("--game", default=GAME)
    args = ap.parse_args()

    build = os.path.join(tempfile.gettempdir(), "audio_test_build")
    os.makedirs(build, exist_ok=True)
    fixtures = os.path.join(build, "fixtures")

    r = subprocess.run([sys.executable, os.path.join(HERE, "gen_fixtures.py"), fixtures],
                       capture_output=True, text=True, encoding="utf-8", errors="replace")
    print((r.stdout or "").strip())
    if r.returncode:
        print(r.stderr)
        return r.returncode

    # Исходники копируем во временную папку вместе с подставным Console.h: "Console.h" в кавычках ищется
    # сначала рядом с файлом, поэтому настоящий core/Console.h иначе перекрыл бы подставной.
    src = os.path.join(build, "src")
    os.makedirs(src, exist_ok=True)
    for name in ("AudioEngine.cpp", "AudioEngine.h", "AudioDecode.cpp", "AudioDecode.h", "AudioMath.h", "AudioSynth.h", "DetachingThread.h"):
        shutil.copyfile(os.path.join(CORE, name), os.path.join(src, name))
    for name in ("pch.h", "Console.h"):
        shutil.copyfile(os.path.join(HERE, "stubs", name), os.path.join(src, name))
    shutil.copyfile(os.path.join(HERE, "audio_test.cpp"), os.path.join(src, "audio_test.cpp"))

    exe = os.path.join(build, "audio_test.exe")
    bat = os.path.join(build, "build.bat")
    lines = [
        "@echo off",
        'call "%s" >nul 2>nul' % VCVARS,
        'cd /d "%s"' % build,
        # stb_vorbis — как C, остальное — C++20
        'cl /nologo /c /O2 /W0 /D_CRT_SECURE_NO_WARNINGS "%s\\stb_vorbis.c" /Fo"%s\\stb_vorbis.obj"' % (EXT, build),
        "if errorlevel 1 exit /b 1",
        'cl /nologo /EHsc /std:c++20 /utf-8 /O2 /W3 /D_CRT_SECURE_NO_WARNINGS /I"%s" '
        '"%s\\audio_test.cpp" "%s\\AudioDecode.cpp" "%s\\AudioEngine.cpp" "%s\\stb_vorbis.obj" '
        '/Fe"%s" /Fo"%s\\\\" /link /SUBSYSTEM:CONSOLE' % (os.path.dirname(EXT), src, src, src, build, exe, build),
        "exit /b %errorlevel%",
    ]
    with open(bat, "w", encoding="utf-8", newline="") as f:
        f.write("\r\n".join(lines) + "\r\n")
    code, out = run(["cmd", "/c", bat])
    if code:
        print(out)
        print("сборка не удалась")
        return code
    for w in [l for l in out.splitlines() if "warning" in l.lower() and ("Audio" in l or "audio_test" in l)][:10]:
        print(w)

    cmd = [exe, fixtures] + ([args.game] if args.engine else [])
    r = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    print((r.stdout or "").strip())
    if r.stderr:
        print(r.stderr.strip())
    return r.returncode


if __name__ == "__main__":
    sys.exit(main())
