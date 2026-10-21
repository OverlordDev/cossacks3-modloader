# Проверка index.json репозитория-индекса ModHub (стандартная библиотека, Python 3.8+).
#
#   python validate_index.py index.json
#
# Для каждой версии каждого мода: скачивает архив релиза, сверяет размер и sha256 с записью, разбирает архив теми же
# правилами, что и установщик ModHub (безопасные пути, никаких исполняемых файлов, manifest.lua с нужным id).
# Код возврата 1 — есть ошибки. Переменная MODHUB_DOWNLOAD_BASE подменяет https://github.com (для тестов).
import hashlib
import io
import json
import os
import re
import sys
import urllib.request
import zipfile

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

BLOCKED = (".exe", ".dll", ".sys", ".scr", ".com", ".bat", ".cmd", ".ps1", ".psm1", ".vbs", ".vbe", ".wsf", ".wsh",
           ".msi", ".msp", ".lnk", ".jar", ".hta", ".cpl", ".reg", ".pif", ".gadget", ".application", ".ocx", ".drv")
RESERVED = {"con", "prn", "aux", "nul", "conin$", "conout$"} | {"com%d" % i for i in range(1, 10)} | {"lpt%d" % i for i in range(1, 10)}
MAX_ARCHIVE = 300 << 20
MAX_FILES = 6000
MAX_TOTAL = 1024 << 20
BASE = os.environ.get("MODHUB_DOWNLOAD_BASE", "https://github.com")

ID_RE = re.compile(r"^[A-Za-z0-9_]{1,48}$")
REPO_RE = re.compile(r"^[A-Za-z0-9_.-]{1,100}/[A-Za-z0-9_.-]{1,100}$")
VER_RE = re.compile(r"^[0-9]+(\.[0-9]+){0,3}([-+][0-9A-Za-z.-]+)?$")
SHA_RE = re.compile(r"^[0-9a-f]{64}$")
TAG_RE = re.compile(r"^[A-Za-z0-9_.\-/]{1,100}$")
CONSTRAINT_RE = re.compile(r"^(\s*(>=|<=|>|<|=|\^|~)?\s*[0-9]+(\.[0-9xX*]+){0,3}\s*,?)+$")


def unsafe_name(name):
    n = name.replace("\\", "/")
    if not n or len(n) > 220 or n.startswith("/") or ":" in n:
        return "bad path"
    if any(ord(c) < 32 or c in '<>|"*?' for c in n):
        return "forbidden character"
    for seg in n.split("/"):
        if seg == "..":
            return "path escapes the folder"
        if seg and seg != "." and seg[-1] in " .":
            return "segment ends with a dot or space"
        if seg.split(".")[0].lower().rstrip() in RESERVED:
            return "reserved Windows name"
    return ""


def check_archive(data, mod_id, version, errors, where):
    try:
        z = zipfile.ZipFile(io.BytesIO(data))
    except zipfile.BadZipFile:
        errors.append("%s: not a zip archive" % where)
        return
    infos = z.infolist()
    if len(infos) > MAX_FILES:
        errors.append("%s: too many files" % where)
        return
    total = 0
    seen = set()
    for i in infos:
        why = unsafe_name(i.filename)
        if why:
            errors.append("%s: unsafe path %r (%s)" % (where, i.filename, why))
            continue
        if (i.external_attr >> 28) == 0xA and (i.create_system == 3):
            errors.append("%s: symbolic link %r" % (where, i.filename))
        if i.flag_bits & 1:
            errors.append("%s: encrypted entries" % where)
        if i.is_dir():
            continue
        if i.filename.lower().endswith(BLOCKED):
            errors.append("%s: executable file %r" % (where, i.filename))
        low = i.filename.lower()
        if low in seen:
            errors.append("%s: duplicate name ignoring case: %r" % (where, i.filename))
        seen.add(low)
        total += i.file_size
        if i.file_size > (1 << 20) and i.compress_size and i.file_size / i.compress_size > 200:
            errors.append("%s: suspicious compression ratio in %r" % (where, i.filename))
    if total > MAX_TOTAL:
        errors.append("%s: unpacks to too much data" % where)
    names = [i.filename.replace("\\", "/") for i in infos if not i.is_dir()]
    tops = {n.split("/")[0] for n in names if "/" in n}
    root = ""
    if len(tops) == 1 and not any("/" not in n for n in names):
        root = tops.pop() + "/"
    manifests = [n for n in names if n[len(root):] == "manifest.lua"]
    if not manifests:
        errors.append("%s: manifest.lua is not at the archive root" % where)
        return
    text = z.read(manifests[0]).decode("utf-8", "replace")
    m = re.search(r'^\s*id\s*=\s*"([^"]+)"', text, re.M)
    if not m or m.group(1) != mod_id:
        errors.append("%s: manifest.lua id %r differs from the index id %r" % (where, m.group(1) if m else None, mod_id))
    v = re.search(r'^\s*version\s*=\s*"([^"]+)"', text, re.M)
    if v and v.group(1) != version:
        errors.append("%s: manifest.lua version %r differs from the index version %r" % (where, v.group(1), version))


def download(url):
    req = urllib.request.Request(url, headers={"User-Agent": "modhub-index-validator"})
    with urllib.request.urlopen(req, timeout=60) as r:
        data = r.read(MAX_ARCHIVE + 1)
    return data


def main(path):
    try:
        index = json.load(open(path, encoding="utf-8"))
    except (OSError, ValueError) as e:
        print("cannot read %s: %s" % (path, e))
        return 1
    errors = []
    if index.get("schema") != 1:
        errors.append("schema must be 1")
    mods = index.get("mods")
    if not isinstance(mods, list):
        print("mods must be a list")
        return 1
    ids = set()
    for n, mod in enumerate(mods):
        if not isinstance(mod, dict):
            errors.append("mods[%d] is not an object" % n)
            continue
        mid = mod.get("id", "")
        where = "mod %r" % mid
        if not ID_RE.match(str(mid)):
            errors.append("%s: bad id" % where)
        if mid in ids:
            errors.append("%s: duplicate id" % where)
        ids.add(mid)
        repo = mod.get("repo", "")
        if not REPO_RE.match(str(repo)):
            errors.append("%s: bad repo %r (owner/name)" % (where, repo))
            continue
        for key in ("name", "description", "author"):
            if not isinstance(mod.get(key, ""), str):
                errors.append("%s: %s must be a string" % (where, key))
        if not isinstance(mod.get("tags", []), list) or not all(isinstance(t, str) for t in mod.get("tags", [])):
            errors.append("%s: tags must be a list of strings" % where)
        for dep in mod.get("requires", []) or []:
            if not ID_RE.match(str(dep)):
                errors.append("%s: bad requires entry %r" % (where, dep))
        versions = mod.get("versions")
        if not isinstance(versions, list) or not versions:
            errors.append("%s: versions must be a non-empty list" % where)
            continue
        for v in versions:
            vw = "%s %s" % (where, v.get("version") if isinstance(v, dict) else "?")
            if not isinstance(v, dict):
                errors.append("%s: not an object" % vw)
                continue
            ver, tag, asset, sha = v.get("version", ""), v.get("tag", ""), v.get("asset", ""), v.get("sha256", "")
            if not VER_RE.match(str(ver)):
                errors.append("%s: bad version" % vw)
            if not TAG_RE.match(str(tag)):
                errors.append("%s: bad tag" % vw)
            if not asset or "/" in asset or "\\" in asset or not str(asset).lower().endswith(".zip"):
                errors.append("%s: asset must be a .zip file name" % vw)
            if not SHA_RE.match(str(sha)):
                errors.append("%s: sha256 must be 64 lowercase hex digits" % vw)
                continue
            for key in ("modloader", "game"):
                c = v.get(key, "")
                if c and not CONSTRAINT_RE.match(str(c)):
                    errors.append("%s: bad %s constraint %r" % (vw, key, c))
            if errors and any(e.startswith(vw) for e in errors):
                continue
            url = "%s/%s/releases/download/%s/%s" % (BASE, repo, tag, asset)
            try:
                data = download(url)
            except Exception as e:  # сеть, 404
                errors.append("%s: cannot download %s (%s)" % (vw, url, e))
                continue
            if len(data) > MAX_ARCHIVE:
                errors.append("%s: archive is larger than %d MB" % (vw, MAX_ARCHIVE >> 20))
                continue
            digest = hashlib.sha256(data).hexdigest()
            if digest != sha:
                errors.append("%s: sha256 mismatch (index %s, download %s)" % (vw, sha[:16], digest[:16]))
                continue
            if v.get("size") and int(v["size"]) != len(data):
                errors.append("%s: size mismatch (index %s, download %d)" % (vw, v["size"], len(data)))
            check_archive(data, mid, ver, errors, vw)
            print("checked %s (%d bytes)" % (vw, len(data)))
    if errors:
        print("\n%d problem(s):" % len(errors))
        for e in errors:
            print("  - " + e)
        return 1
    print("index is valid: %d mod(s)" % len(mods))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else "index.json"))
