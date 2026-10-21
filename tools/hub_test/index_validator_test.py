# Проверка validate_index.py (проверка репозитория-индекса) против подставного GitHub.
#   python tools/hub_test/index_validator_test.py
import json
import os
import subprocess
import sys
import tempfile
import urllib.request

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

HERE = os.path.dirname(os.path.abspath(__file__))
VALIDATOR = os.path.join(HERE, "..", "hub_templates", "index_repo", "validate_index.py")
passed = failed = 0


def check(title, cond, detail=""):
    global passed, failed
    if cond:
        passed += 1
    else:
        failed += 1
        print("FAIL %s %s" % (title, detail))


def run(index_path, base):
    env = dict(os.environ, MODHUB_DOWNLOAD_BASE=base)
    r = subprocess.run([sys.executable, VALIDATOR, index_path], capture_output=True, text=True, encoding="utf-8",
                       errors="replace", env=env, timeout=120)
    return r.returncode, (r.stdout or "") + (r.stderr or "")


srv = subprocess.Popen([sys.executable, os.path.join(HERE, "mock_github.py"), "0"], stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, text=True)
try:
    port = int(srv.stdout.readline().strip().split()[-1])
    base = "http://127.0.0.1:%d/dl" % port
    with tempfile.TemporaryDirectory() as tmp:
        index = json.load(urllib.request.urlopen("http://127.0.0.1:%d/raw/acme/index/main/index.json" % port))
        path = os.path.join(tmp, "index.json")

        def write(obj):
            with open(path, "w", encoding="utf-8") as f:
                json.dump(obj, f)

        # весь индекс mock-а: tampered_mod и idmismatch должны быть пойманы
        write(index)
        code, text = run(path, base)
        check("плохие записи ловятся", code == 1, text[-400:])
        check("подмена sha256 названа", "tampered_mod" in text and "sha256 mismatch" in text, text)
        check("несовпадение id манифеста названо", "idmismatch" in text and "differs from the index id" in text, text)
        check("хорошие моды не ругаются", "mod 'good_mod'" not in text.split("problem(s)")[-1], text)

        # только хорошие
        good = dict(index, mods=[m for m in index["mods"] if m["id"] in ("good_mod", "needs_dep", "old_ml")])
        write(good)
        code, text = run(path, base)
        check("чистый индекс проходит", code == 0 and "index is valid" in text, text[-300:])

        # размер не совпал
        broken = json.loads(json.dumps(good))
        broken["mods"][0]["versions"][0]["size"] += 5
        write(broken)
        code, text = run(path, base)
        check("несовпадение размера ловится", code == 1 and "size mismatch" in text, text[-200:])

        # схема
        for title, mutate, needle in (
            ("плохой id", lambda d: d["mods"][0].update(id="bad id"), "bad id"),
            ("плохой repo", lambda d: d["mods"][0].update(repo="nonsense"), "bad repo"),
            ("плохой sha256", lambda d: d["mods"][0]["versions"][0].update(sha256="xyz"), "sha256 must be"),
            ("архив не zip", lambda d: d["mods"][0]["versions"][0].update(asset="a.txt"), ".zip"),
            ("повтор id", lambda d: d["mods"].append(dict(d["mods"][0])), "duplicate id"),
            ("пустые версии", lambda d: d["mods"][0].update(versions=[]), "versions must be"),
            ("плохое ограничение", lambda d: d["mods"][0]["versions"][0].update(modloader="newer please"), "bad modloader"),
            ("нет релиза (404)", lambda d: d["mods"][0]["versions"][0].update(tag="v9.9.9"), "cannot download"),
        ):
            doc = json.loads(json.dumps(good))
            mutate(doc)
            write(doc)
            code, text = run(path, base)
            check("схема: " + title, code == 1 and needle in text, text[-250:])

        # вредные архивы целиком (из mock-а): исполняемый, подмена пути
        for repo, needle in (("bad_exe", "executable file"), ("bad_slip", "unsafe path"), ("bad_symlink", "symbolic link"),
                             ("bad_nomanifest", "manifest.lua is not at"), ("bad_bomb", "compression ratio")):
            import hashlib
            data = urllib.request.urlopen("%s/acme/%s/releases/download/v1.0.0/%s-1.0.0.zip" % (base, repo, repo)).read()
            doc = {"schema": 1, "mods": [{"id": "bad_mod", "repo": "acme/" + repo, "versions": [
                {"version": "1.0.0", "tag": "v1.0.0", "asset": repo + "-1.0.0.zip", "sha256": hashlib.sha256(data).hexdigest(),
                 "size": len(data)}]}]}
            write(doc)
            code, text = run(path, base)
            check("вредный архив отклонён: " + repo, code == 1 and needle in text, text[-300:])
finally:
    srv.terminate()

print("index validator: %d passed, %d failed" % (passed, failed))
sys.exit(1 if failed else 0)
