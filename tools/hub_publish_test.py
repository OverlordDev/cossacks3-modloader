# Проверка tools/hub_publish.py: архив воспроизводим, устроен так, как ждёт ModHub, а плохие моды отклоняются.
#   python tools/hub_publish_test.py
import hashlib
import json
import os
import subprocess
import sys
import tempfile
import zipfile

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PUBLISH = os.path.join(ROOT, "tools", "hub_publish.py")
passed = failed = 0


def check(title, cond, detail=""):
    global passed, failed
    if cond:
        passed += 1
    else:
        failed += 1
        print("FAIL %s %s" % (title, detail))


def publish(folder, out, *extra):
    r = subprocess.run([sys.executable, PUBLISH, folder, "--out", out, *extra], capture_output=True, text=True,
                       encoding="utf-8", errors="replace", timeout=120)
    return r.returncode, (r.stdout or "") + (r.stderr or "")


def make_mod(base, mod_id="pub_test_mod", version="1.2.3", extra_files=None, manifest_extra=""):
    folder = os.path.join(base, mod_id)
    os.makedirs(os.path.join(folder, "audio"), exist_ok=True)
    with open(os.path.join(folder, "manifest.lua"), "w", encoding="utf-8") as f:
        f.write('return {\n  id = "%s",\n  name = "Pub Test",\n  version = "%s",\n  author = "T",\n'
                '  description = "line one " ..\n    "line two",\n  client = "client.lua",\n  multiplayer = "optional",\n'
                '  tags = { "test", "demo" },\n%s}\n' % (mod_id, version, manifest_extra))
    with open(os.path.join(folder, "client.lua"), "w", encoding="utf-8") as f:
        f.write('log.info("hello")\n')
    with open(os.path.join(folder, "audio", "readme.txt"), "w", encoding="utf-8") as f:
        f.write("data\n")
    for rel, data in (extra_files or {}).items():
        p = os.path.join(folder, *rel.split("/"))
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(data)
    return folder


with tempfile.TemporaryDirectory() as tmp:
    mod = make_mod(tmp)
    out1, out2 = os.path.join(tmp, "o1"), os.path.join(tmp, "o2")
    code, text = publish(mod, out1, "--repo", "acme/pub-test-mod")
    check("публикация проходит", code == 0, text[-300:])
    zpath = os.path.join(out1, "pub_test_mod-1.2.3.zip")
    check("архив назван <id>-<версия>.zip", os.path.isfile(zpath))
    if os.path.isfile(zpath):
        names = zipfile.ZipFile(zpath).namelist()
        check("единственная корневая папка <id>/", all(n.startswith("pub_test_mod/") for n in names), names)
        check("manifest.lua внутри папки", "pub_test_mod/manifest.lua" in names)
        check("вложенные папки на месте", "pub_test_mod/audio/readme.txt" in names)
        digest = hashlib.sha256(open(zpath, "rb").read()).hexdigest()
        check("sha256 в отчёте совпадает с архивом", digest in text)
        # воспроизводимость: тот же мод, другая папка вывода и время — те же байты
        import time
        time.sleep(1.2)
        code2, _ = publish(mod, out2, "--repo", "acme/pub-test-mod")
        z2 = os.path.join(out2, "pub_test_mod-1.2.3.zip")
        check("повторная сборка успешна", code2 == 0)
        check("архив воспроизводим (тот же sha256)", os.path.isfile(z2) and hashlib.sha256(open(z2, "rb").read()).hexdigest() == digest)
        # запись для индекса — корректный JSON
        start = text.index("{\n  \"id\"")
        entry = json.loads(text[start:])
        check("запись индекса: поля", entry["id"] == "pub_test_mod" and entry["repo"] == "acme/pub-test-mod"
              and entry["versions"][0]["tag"] == "v1.2.3" and entry["versions"][0]["sha256"] == digest, entry)
        check("запись индекса: теги из манифеста", entry["tags"] == ["test", "demo"])
        check("запись индекса: описание из склейки строк", entry["description"] == "line one line two", entry["description"])

    # отклонения
    for title, files in (("исполняемый файл", {"tools/helper.exe": b"MZ"}),
                         ("dll", {"native/x.DLL": b"MZ"}),
                         ("служебное имя Windows", {"CON.txt": b"x"}),
                         ("скрипт PowerShell", {"run.ps1": b"x"}),
                         ("имена, различающиеся регистром", {"Data/a.txt": b"1", "data/A.txt": b"2"})):
        bad = make_mod(tmp, "bad_" + str(abs(hash(title)) % 10000), extra_files=files)
        if title.startswith("имена"):
            if os.name == "nt":
                continue  # на регистронезависимой ФС такие файлы не создать
        code, text = publish(bad, os.path.join(tmp, "ob"))
        check("отклонён: " + title, code != 0, text[-200:])
    code, text = publish(make_mod(tmp, "ok_mod_2", "2.0.0", manifest_extra='  modloader = ">=0.2",\n'), os.path.join(tmp, "o3"))
    check("поля modloader попадают в запись", code == 0 and '"modloader": ">=0.2"' in text, text[-300:])

    # мод с ошибкой для modcheck (неизвестное событие) не публикуется
    broken = make_mod(tmp, "broken_mod")
    with open(os.path.join(broken, "client.lua"), "w", encoding="utf-8") as f:
        f.write('events.on("unit.spwan", function() end)\n')
    code, text = publish(broken, os.path.join(tmp, "o4"))
    check("modcheck останавливает публикацию", code != 0, text[-200:])
    code, text = publish(broken, os.path.join(tmp, "o5"), "--no-modcheck")
    check("--no-modcheck пропускает проверку", code == 0, text[-200:])

    # плохой id
    badid = make_mod(tmp, "ok_mod_3")
    p = os.path.join(badid, "manifest.lua")
    open(p, "w", encoding="utf-8").write('return { id = "bad id!", version = "1.0.0", client = "client.lua" }')
    code, text = publish(badid, os.path.join(tmp, "o6"), "--no-modcheck")
    check("плохой id отклонён", code != 0)
    code, text = publish(os.path.join(tmp, "no_such"), os.path.join(tmp, "o7"))
    check("нет папки — понятная ошибка", code != 0)

print("hub_publish: %d passed, %d failed" % (passed, failed))
sys.exit(1 if failed else 0)
