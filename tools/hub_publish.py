# Публикация мода в ModHub: проверка, архив <id>-<версия>.zip и готовая запись для индекса.
#
#   python tools/hub_publish.py examples/mods/my_mod
#   python tools/hub_publish.py my_mod --repo owner/my-mod --out dist
#
# Что делает:
#   1. гоняет tools/modcheck.py — мод с ошибками не публикуется;
#   2. проверяет то, что ModHub проверит при установке (пути, запрещённые файлы, размеры), чтобы автор
#      узнал об отказе у себя, а не у игрока;
#   3. собирает zip так, как его ждёт ModHub: единственная корневая папка <id>/, внутри manifest.lua;
#      архив воспроизводим (фиксированные даты, порядок) — одинаковый мод даёт одинаковый sha256;
#   4. печатает sha256, размер и JSON-запись для index.json.
# Архив нужно приложить к GitHub Release с тегом v<версия> (шаблон Action: tools/hub_templates/release.yml).
import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
import zipfile

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LUA = os.path.join(ROOT, "tools", "api_test", "lua.exe")

# То же, что в core/Zip.cpp (ExtensionBlocked): исполняемое в моде запрещено
BLOCKED = (".exe", ".dll", ".sys", ".scr", ".com", ".bat", ".cmd", ".ps1", ".psm1", ".vbs", ".vbe", ".wsf", ".wsh",
           ".msi", ".msp", ".lnk", ".jar", ".hta", ".cpl", ".reg", ".pif", ".gadget", ".application", ".ocx", ".drv")
RESERVED = {"con", "prn", "aux", "nul", "conin$", "conout$"} | {"com%d" % i for i in range(1, 10)} | {"lpt%d" % i for i in range(1, 10)}
SKIP_DIRS = {".git", ".github", ".vs", "__pycache__", "node_modules", "dist"}
SKIP_FILES = {".gitignore", ".gitattributes", "thumbs.db", ".ds_store"}
FIXED_DATE = (2026, 1, 1, 0, 0, 0)
MAX_FILES, MAX_TOTAL, MAX_FILE = 6000, 1024 << 20, 256 << 20


LUA_JSON = r"""
local BS = string.char(92)
local function enc(v)
  local t = type(v)
  if t == "string" then
    -- управляющие символы, кавычка и обратная косая — в виде \u00XX
    local e = v:gsub('[%c"' .. BS .. ']', function(c) return BS .. string.format("u%04x", c:byte()) end)
    return '"' .. e .. '"'
  elseif t == "number" or t == "boolean" then return tostring(v)
  elseif t == "table" then
    local n = #v
    local parts = {}
    if n > 0 then
      for i = 1, n do parts[i] = enc(v[i]) end
      return "[" .. table.concat(parts, ",") .. "]"
    end
    for k, x in pairs(v) do parts[#parts + 1] = enc(tostring(k)) .. ":" .. enc(x) end
    return "{" .. table.concat(parts, ",") .. "}"
  end
  return "null"
end
local f = assert(loadfile(arg[1], "t", {}))
io.write(enc(f()))
"""


def read_manifest(folder):
    """manifest.lua исполняется настоящим Lua в пустом окружении — как это делает модлоадер."""
    path = os.path.join(folder, "manifest.lua")
    if not os.path.isfile(path):
        sys.exit("нет manifest.lua в " + folder)
    import tempfile
    with tempfile.TemporaryDirectory() as tmp:
        script = os.path.join(tmp, "manifest_json.lua")
        with open(script, "w", encoding="utf-8") as f:
            f.write(LUA_JSON)
        r = subprocess.run([LUA, script, path], capture_output=True, text=True, encoding="utf-8", errors="replace",
                           stdin=subprocess.DEVNULL, timeout=30)
    if r.returncode:
        sys.exit("manifest.lua не читается: " + (r.stderr or r.stdout).strip())
    try:
        t = json.loads(r.stdout)
    except ValueError:
        sys.exit("manifest.lua должен возвращать таблицу")
    if not isinstance(t, dict):
        sys.exit("manifest.lua должен возвращать таблицу")
    str_fields = {k: t[k] for k in ("id", "name", "version", "author", "description", "repo", "modloader", "game",
                                    "multiplayer") if isinstance(t.get(k), str)}
    def strlist(v):
        return [x for x in v if isinstance(x, str)] if isinstance(v, list) else ([v] if isinstance(v, str) else [])
    str_fields["tags"] = strlist(t.get("tags"))
    str_fields["requires"] = strlist(t.get("requires"))
    return str_fields


def check_names(folder):
    problems, files, total = [], [], 0
    for dirpath, dirnames, filenames in os.walk(folder):
        dirnames[:] = sorted(d for d in dirnames if d not in SKIP_DIRS)
        for name in sorted(filenames):
            if name.lower() in SKIP_FILES:
                continue
            full = os.path.join(dirpath, name)
            rel = os.path.relpath(full, folder).replace("\\", "/")
            size = os.path.getsize(full)
            total += size
            lower = rel.lower()
            if lower.endswith(BLOCKED):
                problems.append("исполняемый файл запрещён: " + rel)
            for seg in rel.split("/"):
                base = seg.split(".")[0].lower().rstrip()
                if base in RESERVED:
                    problems.append("зарезервированное имя Windows: " + rel)
                if seg.endswith((" ", ".")) and seg != ".":
                    problems.append("имя оканчивается точкой или пробелом: " + rel)
            if any(ch in rel for ch in '<>|"*?:') or any(ord(ch) < 32 for ch in rel):
                problems.append("недопустимый символ в имени: " + rel)
            if len(rel) > 220:
                problems.append("слишком длинный путь: " + rel)
            if size > MAX_FILE:
                problems.append("файл больше %d МБ: %s" % (MAX_FILE >> 20, rel))
            files.append((rel, full))
    lower_names = [r.lower() for r, _ in files]
    for dup in {n for n in lower_names if lower_names.count(n) > 1}:
        problems.append("имена различаются только регистром: " + dup)
    if len(files) > MAX_FILES:
        problems.append("слишком много файлов: %d (предел %d)" % (len(files), MAX_FILES))
    if total > MAX_TOTAL:
        problems.append("мод слишком велик: %d МБ" % (total >> 20))
    return problems, files, total


def build_zip(mod_id, files, out_path):
    with zipfile.ZipFile(out_path, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for rel, full in sorted(files):
            info = zipfile.ZipInfo(mod_id + "/" + rel, FIXED_DATE)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o100644 << 16
            with open(full, "rb") as f:
                z.writestr(info, f.read())


def git_commit(folder):
    try:
        r = subprocess.run(["git", "-C", folder, "rev-parse", "HEAD"], capture_output=True, text=True)
        return r.stdout.strip() if r.returncode == 0 else ""
    except OSError:
        return ""


def main():
    ap = argparse.ArgumentParser(description="Подготовить мод к публикации в ModHub")
    ap.add_argument("folder", help="папка мода (в ней manifest.lua)")
    ap.add_argument("--repo", help="владелец/репозиторий на GitHub (если не указан repo в manifest.lua)")
    ap.add_argument("--out", default="dist", help="куда класть архив (по умолчанию dist)")
    ap.add_argument("--no-modcheck", action="store_true", help="не гонять tools/modcheck.py")
    args = ap.parse_args()

    folder = os.path.abspath(args.folder)
    if not os.path.isdir(folder):
        sys.exit("нет такой папки: " + folder)
    m = read_manifest(folder)
    mod_id, version = m.get("id", ""), m.get("version", "")
    if not re.fullmatch(r"[A-Za-z0-9_]{1,48}", mod_id):
        sys.exit("id в manifest.lua: латиница, цифры и _ (до 48 знаков), сейчас: %r" % mod_id)
    if not version:
        sys.exit("в manifest.lua нет version — релизу нужен номер версии")

    if not args.no_modcheck:
        r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "modcheck.py"), folder], capture_output=True,
                           text=True, encoding="utf-8", errors="replace")
        print(r.stdout.strip())
        if r.returncode != 0:
            sys.exit("modcheck нашёл ошибки — исправьте перед публикацией")

    problems, files, total = check_names(folder)
    if problems:
        print("ModHub отклонит этот мод при установке:")
        for p in problems:
            print("  - " + p)
        sys.exit(1)

    os.makedirs(args.out, exist_ok=True)
    asset = "%s-%s.zip" % (mod_id, version)
    out_path = os.path.join(args.out, asset)
    build_zip(mod_id, files, out_path)
    data = open(out_path, "rb").read()
    digest = hashlib.sha256(data).hexdigest()

    repo = args.repo or m.get("repo", "")
    entry = {
        "id": mod_id,
        "name": m.get("name", mod_id),
        "description": m.get("description", ""),
        "author": m.get("author", ""),
        "repo": repo or "ВЛАДЕЛЕЦ/РЕПОЗИТОРИЙ",
        "tags": m.get("tags", []),
        "requires": m.get("requires", []),
        "versions": [{
            "version": version, "tag": "v" + version, "asset": asset, "sha256": digest, "size": len(data),
            "commit": git_commit(folder),
            **({"modloader": m["modloader"]} if m.get("modloader") else {}),
            **({"game": m["game"]} if m.get("game") else {}),
        }],
    }
    print()
    print("архив:    %s  (%d файлов, %.1f КБ)" % (out_path, len(files), len(data) / 1024))
    print("sha256:   " + digest)
    print()
    print("1. Создайте на GitHub релиз с тегом v%s и приложите %s" % (version, asset))
    print("   (или положите tools/hub_templates/release.yml в .github/workflows/ — релиз соберётся сам по тегу).")
    print("2. Добавьте тему cossacks3-mod в репозиторий — тогда мод найдётся в разделе «Сообщество».")
    print("3. Для раздела «Проверен» отправьте запись в index.json индекс-репозитория (pull request):")
    print()
    print(json.dumps(entry, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
